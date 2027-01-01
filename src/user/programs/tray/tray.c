/*
 * tray - the session's items at the right end of the strip: the volume and
 * the clock, and the firewall's item while it blocked connections lately.
 *
 *   tray        run as part of the session (/etc/session)
 *   tray -p     the same, and show the volume popup at once (for testing)
 *
 * The strip belongs to the display server; we only hand it short texts
 * (WIN_TRAY, see rat/window.h) and it draws them. A click on an item comes
 * back as a WIN_EVENT_TRAY message. A click on the volume opens a popup
 * under it: a slider for the master volume and a mute button. It closes
 * when it loses focus (a click anywhere else), on Escape, or on a second
 * click on the item. In the popup: Up/Down change the volume by 5%, M mutes.
 *
 * The volume is audiod's master volume. Other programs may change it too
 * (Lua's audio.master), so we ask audiod for it again every second.
 *
 * The user's volumes (volumes.h: the master and each app's) are applied
 * once audiod answers, at the start of the session, and again when it was
 * restarted; a master volume changed in the popup is saved when the popup
 * closes. "Volume !" in orange: the speaker protection is off (docs/sound.md).
 * The popup's Mixer... button
 * (or X) starts the volume mixer, /bin/volumemixerdlg, for the app volumes.
 *
 * The sound links the user made in the patch window (audiopatch.h) are made
 * again here, when the programs they belong to come back.
 */

#include "rat.h"
#include "libintl.h"                /* its words: domain "tray" */
#include "gfx.h"
#include "audio.h"
#include "audionode.h"
#include "audiopatch.h"
#include "userdir.h"
#include "volumes.h"
#include "fs.h"
#include "tz.h"                     /* the clock: lib/tzclock.c */
#include <rat/net.h>
#include <rat/window.h>

enum { SLOT_CLOCK = 0, SLOT_VOLUME = 1, SLOT_FIREWALL = 2, SLOT_LISTEN = 3 };   /* slot 0 is the rightmost */

/* The popup. */
#define POP_W      72
#define POP_H      188
#define TRACK_TOP  44
#define TRACK_BOT  140                          /* 96 px of travel */
#define MUTE_Y     146
#define MUTE_H     16
#define MIXER_Y    166                          /* the Mixer... button, MUTE_H tall */

#define BG         0x1E2A36                     /* the strip's own dark colour */
#define BORDER     0x3A6EA5
#define TEXT       0xF5F5F5
#define DIM        0x8FA3B5
#define TRACK      0x2E3B48
#define LEVEL      0x3A6EA5
#define LEVEL_MUTE 0x55606B
#define ALERT      0xF0A030

static int64_t display = -1;
static char sent[WIN_TRAY_SLOTS][WIN_TRAY_TEXT];   /* what the server shows now */

/* Volume state: audiod's master volume (0..256); `saved` is what mute took
   away, so unmute can give it back. */
static int have_audio;
static uint32_t master = AUDIO_VOLUME_UNITY;
static uint32_t saved = AUDIO_VOLUME_UNITY;
static int64_t applied_to = -1;     /* the audiod (pid) that has the user's saved volumes */
static int hurry;                   /* audiod ended: looks for the new one, 1/10 s apart */
static int protected = 1;           /* its speaker protection is on */
static uint32_t master_at_open;     /* to save the master only if it changed */
static uint64_t mixer_pid;          /* volumemixerdlg while it runs, else 0 */

static struct gfx_window pop;
static int pop_open, dragging;

/* Copy at most size-1 characters and always end with a 0. */
static void copy_text(char *dst, const char *src, size_t size)
{
    size_t i = 0;
    for (; src[i] && i + 1 < size; i++)
        dst[i] = src[i];
    dst[i] = 0;
}

/* ---- The strip items ---------------------------------------------------- */

/* Tell the server an item's text, if it changed. Until our desktop window
   exists the server refuses us (we are not yet "the session's user"): the
   text stays unsent and the next pass tries again. */
static void set_item(uint32_t slot, const char *text)
{
    if (display < 0 || strcmp(sent[slot], text) == 0)
        return;
    struct win_tray_request rq = { .op = WIN_TRAY, .slot = slot };
    copy_text(rq.text, text, WIN_TRAY_TEXT);
    struct win_tray_reply rp = { .status = RAT_EINVAL };
    if (sys_call((uint64_t)display, &rq, sizeof rq, &rp, sizeof rp) == sizeof rp &&
        rp.status == 0)
        copy_text(sent[slot], text, WIN_TRAY_TEXT);
}

static uint32_t percent(uint32_t v) { return (v * 100 + AUDIO_VOLUME_UNITY / 2) / AUDIO_VOLUME_UNITY; }

#define _(s) gettext(s)

static void volume_text(char *buf, size_t size)
{
    if (!have_audio)
        rat_snprintf(buf, size, "%s", _("no sound"));
    else if (master == 0)
        /* TRANSLATORS: the tray's volume item, short: "vol mute", "vol 80%". */
        rat_snprintf(buf, size, "%s", _("vol mute"));
    else
        rat_snprintf(buf, size, _("vol %u%%"), percent(master));
}

/* The weekday and the local time, the user's language's way: "Tue 3:04 PM",
   "Di. 15:04" (lib/intlfmt.c; the zone and 12/24 hours: lib/tzclock.c). */
static void update_clock(void)
{
    struct intl_time it;
    char buf[WIN_TRAY_TEXT];
    if (tz_clock_now(&it, 1) == 0) {
        intl_strftime(buf, sizeof buf, "%a %R", &it);
    } else
        rat_snprintf(buf, sizeof buf, "--:--");
    set_item(SLOT_CLOCK, buf);
}

/* ---- The volume ---------------------------------------------------------- */

static void read_volume(void)
{
    struct audio_info info;
    have_audio = audio_peek_info(&info) == 0;   /* peek: leave the peak meter alone */
    if (have_audio) {
        master = info.master_volume;
        protected = info.protection != 0;
    }
}

static void set_volume(int v)
{
    if (v < 0) v = 0;
    if (v > AUDIO_VOLUME_UNITY) v = AUDIO_VOLUME_UNITY;
    if (audio_set_master((uint32_t)v) == 0)
        master = (uint32_t)v;
}

static void toggle_mute(void)
{
    if (master > 0) {
        saved = master;
        set_volume(0);
    } else {
        set_volume(saved ? (int)saved : AUDIO_VOLUME_UNITY);
    }
}

/* The user's saved volumes into audiod: once, when it first answers. A
   restarted audiod is another one, with every volume at 100%. */
static void apply_saved(void)
{
    char path[FS_PATH_MAX];
    struct volumes v;
    int64_t audiod = sys_lookup("audio");
    if (!have_audio || audiod < 0 || audiod == applied_to)
        return;
    applied_to = audiod;
    hurry = 0;
    sys_watch((uint64_t)audiod);        /* its end wakes us: the next one is loud until then */
    if (volumes_path(path, sizeof path))
        volumes_load(path, &v);         /* missing file: the defaults */
    else
        volumes_defaults(&v);
    volumes_apply(&v);                  /* resets first: nothing of the last user's */
    read_volume();
}

/* ---- The volume mixer ----------------------------------------------------- */

#define MIXER_PATH "/bin/volumemixerdlg"
#define FWSET_PATH "/bin/fwset"
static uint8_t image[512 * 1024];

/* Start a session program (a dialog), with our environment (the mixer
   finds the volume file through LOCALAPPDATA). -> its pid, or < 0. */
static int64_t start_program(const char *path, const char *name)
{
    struct fs_stat st;
    int64_t f = fs_open(path, FS_READ_ACCESS, 0, &st);
    if (f < 0)
        return f;
    uint64_t done = 0;
    if (st.size <= sizeof image)
        while (done < st.size) {
            int64_t n = fs_read((uint32_t)f, done, image + done, st.size - done);
            if (n <= 0)
                break;
            done += (uint64_t)n;
        }
    fs_close((uint32_t)f);
    if (done != st.size || st.size == 0)
        return RAT_EIO;

    char block[2048];                   /* argv[0], then NAME=value strings */
    size_t len = strlen(name) + 1;
    memcpy(block, name, len);
    uint64_t envc = 0;
    char **envp = rat_environ();
    for (int i = 0; envp && envp[i]; i++) {
        if (!memcmp(envp[i], "RAT_EXE=", 8))
            continue;                   /* our own path (for ld.so), not the dialog's */
        size_t l = strlen(envp[i]) + 1;
        if (len + l > sizeof block)
            break;
        memcpy(block + len, envp[i], l);
        len += l;
        envc++;
    }
    struct rat_spawn sp = {
        .image = (uint64_t)image, .image_size = st.size, .name = (uint64_t)name,
        .args = (uint64_t)block, .args_size = len, .argc = 1, .envc = envc, .path = (uint64_t)path,
    };
    return sys_spawn_full(&sp);
}

/* The mixer: not twice; while one runs, nothing happens. */
static void start_mixer(void)
{
    if (mixer_pid)
        return;
    int64_t pid = start_program(MIXER_PATH, "volumemixerdlg");
    if (pid > 0) {
        mixer_pid = (uint64_t)pid;
        sys_watch(mixer_pid);           /* RAT_MSG_EXITED clears mixer_pid */
    }
}

/* ---- The firewall ---------------------------------------------------------- */

/* While connections were blocked in the last 5 minutes, an item says how
   many (from netd's ring of the last 32); a click opens the Firewall
   panel. A port scan noticed after we started is a notification. We ask
   netd every 2 seconds; without netd there is no item. */
#define FW_RECENT_S 300
static union {
    struct net_reply rp;
    uint8_t bytes[sizeof(struct net_reply) + sizeof(struct net_fw_status) +
                  NET_FW_RULES_MAX * sizeof(struct net_fw_rule)];
} fw_out;
static int64_t net = -1;
static uint64_t fw_scans = UINT64_MAX;  /* scans netd had noticed when we first asked */
static uint64_t fwset_pid;
static uint32_t fw_tick;

static int fw_call(uint32_t op)
{
    if (net < 0 && (net = sys_lookup(NET_NAME)) < 0)
        return -1;
    struct net_request q;
    memset(&q, 0, sizeof q);
    q.op = op;
    if (sys_call((uint64_t)net, &q, sizeof q, &fw_out, sizeof fw_out) < 0 || fw_out.rp.status != 0) {
        net = -1;                       /* it may have been restarted */
        return -1;
    }
    return 0;
}

static void update_firewall(void)
{
    if (fw_tick++ % 2)
        return;
    char buf[WIN_TRAY_TEXT] = "";
    struct net_fw_status st;
    if (fw_call(NET_FW_STATUS) == 0) {
        memcpy(&st, fw_out.rp.data, sizeof st);
        if (fw_scans == UINT64_MAX)
            fw_scans = st.scans_seen;
        if (st.scans_seen > fw_scans) {
            fw_scans = st.scans_seen;
            char ip[16], body[200];
            rat_snprintf(ip, sizeof ip, "%u.%u.%u.%u", st.scan_ip >> 24, st.scan_ip >> 16 & 255,
                         st.scan_ip >> 8 & 255, st.scan_ip & 255);
            rat_snprintf(body, sizeof body,
                         _("%s tried %d ports of this computer in a few seconds. The firewall blocked them."),
                         ip, NET_FW_SCAN_PORTS);
            gfx_notify_full(_("Firewall"), _("A port scan"), body, "/usr/share/icons/firewall.bmp", 8000);
        }
        if (st.enabled && st.block_age_s < FW_RECENT_S && fw_call(NET_FW_LOG) == 0) {
            const struct net_fw_event *e = (const struct net_fw_event *)fw_out.rp.data;
            uint32_t n = 0;
            while (n < fw_out.rp.len && e[n].age_ms < FW_RECENT_S * 1000u)
                n++;
            if (n)
                /* TRANSLATORS: the tray's firewall item, short: connections
                   blocked in the last minutes ("32+": at least that many). */
                rat_snprintf(buf, sizeof buf, n == NET_FW_LOG_MAX ? _("fw %u+") : _("fw %u"), n);
        }
    }
    set_item(SLOT_FIREWALL, buf);
}

/* How many programs' nodes in the graph hear node `from` (0: any at all);
   *name: the last one's. */
static uint32_t listeners(const struct audio_graph *g, uint32_t from, const char **name)
{
    uint32_t count = 0;
    for (uint32_t i = 0; i < g->nodes; i++) {
        int hears = 0;
        for (uint32_t l = 0; l < g->links; l++)
            hears |= g->link[l].to == g->node[i].id && (!from || g->link[l].from == from);
        if (hears && g->node[i].uid != AUDIO_SYSTEM) {
            *name = g->node[i].name;
            count++;
        }
    }
    return count;
}

/* Who listens: the programs' nodes in the audio graph that hear something (a
   recorder, an effect, a sound card in software). Nobody listens unseen, and
   to the microphone least of all: that one comes first. */
static void update_listeners(void)
{
    static struct audio_graph g;
    char buf[2 * WIN_TRAY_TEXT] = "";
    const char *name = 0;
    uint32_t count = 0, mic = 0;
    int mic_on = 0;
    if (have_audio && audio_get_graph(&g) == 0) {
        for (uint32_t i = 0; i < g.nodes; i++)
            if (g.node[i].uid == AUDIO_SYSTEM && !strcmp(g.node[i].name, AUDIO_MIC_NAME))
                mic = g.node[i].id;
        for (uint32_t l = 0; mic && l < g.links; l++)
            mic_on |= g.link[l].from == mic;
        count = listeners(&g, mic_on ? mic : 0, &name);
    }
    if (mic_on && count == 1)
        /* TRANSLATORS: the tray's sign that a program (%s, its name) hears
           the microphone. Short. */
        rat_snprintf(buf, sizeof buf, _("mic: %s"), name);
    else if (mic_on && count)
        /* TRANSLATORS: the same for several programs: how many. */
        rat_snprintf(buf, sizeof buf, _("mic: %u"), count);
    else if (mic_on)
        /* TRANSLATORS: the tray's sign that the microphone is on, but no
           program hears it: it is played on the speakers. Short. */
        rat_snprintf(buf, sizeof buf, "%s", _("mic: on"));
    else if (count == 1)
        /* TRANSLATORS: the tray's sign that a program (%s, its name) hears
           what is played: a recorder, an effect. Short. */
        rat_snprintf(buf, sizeof buf, _("hears: %s"), name);
    else if (count)
        /* TRANSLATORS: the same for several programs: how many. */
        rat_snprintf(buf, sizeof buf, _("hears: %u"), count);
    /* Too long: cut between two characters, not in one. */
    size_t n = strlen(buf);
    if (n >= WIN_TRAY_TEXT) {
        n = WIN_TRAY_TEXT - 1;
        while (n && ((unsigned char)buf[n] & 0xC0) == 0x80)
            n--;
        buf[n] = 0;
    }
    set_item(SLOT_LISTEN, buf);
}

/* ---- The remembered sound links ------------------------------------------- */

/* The links made in the patch window. -1: there are none. */
static int load_links(struct audio_patch *p)
{
    static char text[AUDIO_PATCH_TEXT];
    char path[FS_PATH_MAX], home[FS_PATH_MAX];
    const char *data = rat_getenv("LOCALAPPDATA");
    if (data && data[0])
        rat_snprintf(path, sizeof path, "%s/" AUDIO_PATCH_FILE, data);
    else if (user_home(home, sizeof home))
        rat_snprintf(path, sizeof path, "%s/.config/" AUDIO_PATCH_FILE, home);
    else
        return -1;
    struct fs_stat st;
    int64_t f = fs_open(path, FS_READ_ACCESS, 0, &st);
    if (f < 0)
        return -1;
    uint64_t got = 0;
    while (got < sizeof text) {
        int64_t n = fs_read((uint32_t)f, got, text + got, sizeof text - got);
        if (n <= 0)
            break;
        got += (uint64_t)n;
    }
    fs_close((uint32_t)f);
    audio_patch_read(p, text, got);
    return p->count ? 0 : -1;
}

/*
 * Once a second: did nodes come that have remembered links? A program first
 * adds its node and then links it itself, if it does; so a node counts only
 * when it is here for the second time. What is refused (somebody else's
 * node, we are not in the group audio) stays as it is, and then Programs
 * keeps its way to the card too: rather a raw sound than none.
 */
static void update_links(void)
{
    static struct audio_graph g;
    static struct audio_patch p;
    static struct audio_graph_link add[AUDIO_LINKS_MAX], cut[AUDIO_LINKS_MAX];
    static uint32_t done[AUDIO_NODES_MAX], seen[AUDIO_NODES_MAX];   /* 0: none */
    static int64_t of = -1, last;
    int64_t now = sys_clock();
    if (!have_audio || (last && now - last < 900000000))
        return;
    last = now;
    if (of != applied_to) {                 /* another audiod counts from 1 again */
        of = applied_to;
        memset(done, 0, sizeof done);
        memset(seen, 0, sizeof seen);
    }
    if (audio_get_graph(&g) != 0)
        return;

    uint32_t known[AUDIO_NODES_MAX], here[AUDIO_NODES_MAX] = { 0 }, fresh = 0;
    for (uint32_t i = 0; i < g.nodes; i++) {
        int is_done = 0, was_seen = 0;
        here[i] = g.node[i].id;
        for (int k = 0; k < AUDIO_NODES_MAX; k++) {
            is_done |= done[k] == here[i];
            was_seen |= seen[k] == here[i];
        }
        known[i] = is_done || !was_seen ? here[i] : 0;      /* 0: this one is new */
        fresh += !known[i];
        done[i] = is_done || was_seen ? here[i] : 0;
    }
    for (uint32_t i = g.nodes; i < AUDIO_NODES_MAX; i++)
        done[i] = 0;
    memcpy(seen, here, sizeof seen);
    if (!fresh || load_links(&p) != 0)
        return;

    uint32_t adds, cuts;
    audio_patch_plan(&p, &g, known, g.nodes, add, &adds, cut, &cuts);
    for (uint32_t i = 0; i < adds; i++)
        if (audio_link(add[i].from, add[i].out, add[i].to, add[i].in) != 0)
            for (uint32_t k = 0; k < cuts; k++)
                if (cut[k].to == add[i].to && cut[k].in == add[i].in)
                    cut[k].from = 0;
    for (uint32_t k = 0; k < cuts; k++)
        if (cut[k].from)
            audio_unlink(cut[k].from, cut[k].out, cut[k].to, cut[k].in);
}

static void start_fwset(void)
{
    if (fwset_pid)
        return;
    int64_t pid = start_program(FWSET_PATH, "fwset");
    if (pid > 0) {
        fwset_pid = (uint64_t)pid;
        sys_watch(fwset_pid);
    }
}

/* A message for us that is not an event of the popup's window. */
static void tray_event(const struct rat_message *msg);

static void handle_message(const struct rat_message *msg)
{
    if (msg->sender == (uint64_t)display && msg->type == WIN_EVENT_TRAY) {
        tray_event(msg);
    } else if (msg->sender == RAT_KERNEL_PID && msg->type == RAT_MSG_EXITED) {
        uint64_t pid;
        memcpy(&pid, msg->data, sizeof pid);
        if (pid == mixer_pid)
            mixer_pid = 0;
        if (pid == fwset_pid)
            fwset_pid = 0;
        if ((int64_t)pid == applied_to)
            hurry = 100;                        /* 10 s, then once a second again */
    }
}

/* ---- The popup ----------------------------------------------------------- */

/* s centred in the popup at y. */
static void ctext(int y, const char *s, uint32_t color, int scale)
{
    gfx_text(&pop, (POP_W - gfx_text_width(&pop, s, scale)) / 2, y, s, color, scale);
}

static void draw_popup(void)
{
    char buf[32];
    gfx_fill(&pop, 0, 0, POP_W, POP_H, BORDER);
    gfx_fill(&pop, 1, 1, POP_W - 2, POP_H - 2, BG);
    rat_snprintf(buf, sizeof buf, protected ? "%s" : "%s !", _("Volume"));
    ctext(6, buf, protected ? DIM : ALERT, 1);

    if (!have_audio) {
        ctext(70, _("no sound"), TEXT, 1);
        gfx_show(&pop);
        return;
    }
    if (master == 0)
        rat_snprintf(buf, sizeof buf, "%s", _("mute"));
    else
        rat_snprintf(buf, sizeof buf, "%u%%", percent(master));
    ctext(18, buf, TEXT, gfx_text_width(&pop, buf, 2) <= POP_W - 8 ? 2 : 1);

    /* The track, filled from the bottom up to the level, and the knob. */
    int cx = POP_W / 2;
    int level_y = TRACK_BOT - (int)(master * (TRACK_BOT - TRACK_TOP) / AUDIO_VOLUME_UNITY);
    gfx_fill(&pop, cx - 4, TRACK_TOP, 8, TRACK_BOT - TRACK_TOP, TRACK);
    gfx_fill(&pop, cx - 4, level_y, 8, TRACK_BOT - level_y, master ? LEVEL : LEVEL_MUTE);
    gfx_fill(&pop, cx - 12, level_y - 3, 24, 6, TEXT);

    /* The mute button. */
    const char *label = master ? _("Mute") : _("Unmute");
    gfx_fill(&pop, 8, MUTE_Y, POP_W - 16, MUTE_H, BORDER);
    gfx_fill(&pop, 9, MUTE_Y + 1, POP_W - 18, MUTE_H - 2, master ? BG : LEVEL_MUTE);
    ctext(MUTE_Y + 4, label, TEXT, 1);

    /* Mixer...: the volume of each app. */
    gfx_fill(&pop, 8, MIXER_Y, POP_W - 16, MUTE_H, BORDER);
    gfx_fill(&pop, 9, MIXER_Y + 1, POP_W - 18, MUTE_H - 2, BG);
    ctext(MIXER_Y + 4, _("Mixer..."), TEXT, 1);
    gfx_show(&pop);
}

static void open_popup(int x)
{
    if (pop_open)
        return;
    read_volume();
    if (gfx_open_plain(&pop, x, 0, POP_W, POP_H, _("Volume")) < 0)   /* the server puts
                                                                      it under the strip */
        return;
    pop_open = 1;
    dragging = 0;
    master_at_open = master;
    draw_popup();
}

static void close_popup(void)
{
    if (!pop_open)
        return;
    gfx_close(&pop);
    pop_open = dragging = 0;
    if (have_audio && master != master_at_open)
        volumes_save_master(master);    /* the user's, for the next session */
}

/* The slider follows the pointer's height while the button is held. */
static void slide_to(int y)
{
    set_volume((TRACK_BOT - y) * AUDIO_VOLUME_UNITY / (TRACK_BOT - TRACK_TOP));
}

static void popup_event(const struct gfx_event *ev)
{
    if (ev->type == WIN_EVENT_FOCUS && !ev->focused) {
        close_popup();                          /* clicked elsewhere */
    } else if (ev->type == WIN_EVENT_KEY && ev->key.pressed) {
        int step = AUDIO_VOLUME_UNITY / 20;     /* 5% */
        if (ev->key.scancode == 0x01)
            close_popup();                      /* Escape */
        else if (ev->key.scancode == 0x48 && ev->key.extended)
            set_volume((int)master + step);     /* Up */
        else if (ev->key.scancode == 0x50 && ev->key.extended)
            set_volume((int)master - step);     /* Down */
        else if (ev->key.ascii == 'm' || ev->key.ascii == 'M')
            toggle_mute();
        else if (ev->key.ascii == 'x' || ev->key.ascii == 'X') {
            close_popup();
            start_mixer();
        } else
            return;
        if (pop_open)
            draw_popup();
    } else if (ev->type == WIN_EVENT_MOUSE && have_audio) {
        if (ev->kind == WIN_MOUSE_PRESS && (ev->buttons & INPUT_BUTTON_LEFT)) {
            if (ev->y >= MUTE_Y && ev->y < MUTE_Y + MUTE_H) {
                toggle_mute();
            } else if (ev->y >= MIXER_Y && ev->y < MIXER_Y + MUTE_H) {
                close_popup();
                start_mixer();
                return;
            } else if (ev->y >= TRACK_TOP - 8 && ev->y <= TRACK_BOT + 8) {
                dragging = 1;
                slide_to(ev->y);
            }
        } else if (ev->kind == WIN_MOUSE_MOVE && dragging) {
            slide_to(ev->y);
        } else if (ev->kind == WIN_MOUSE_RELEASE) {
            dragging = 0;
        } else {
            return;
        }
        draw_popup();
    }
}

/* A click on one of our items in the strip. */
static void tray_event(const struct rat_message *msg)
{
    struct win_tray_event e;
    memcpy(&e, msg->data, sizeof e);
    if (e.slot == SLOT_FIREWALL) {
        start_fwset();
        return;
    }
    if (e.slot != SLOT_VOLUME)
        return;
    if (pop_open)
        close_popup();                          /* a second click puts it away */
    else
        open_popup(e.x + e.w - POP_W);          /* right-aligned under the item */
}

int main(uint64_t argc, uint64_t argv_address)
{
    char **argv = (char **)argv_address;
    textdomain("tray");
    while ((display = sys_lookup("display")) < 0)
        sys_sleep(100);
    int popup_at_start = argc > 1 && strcmp(argv[1], "-p") == 0;

    for (;;) {
        /* Once a second (or after anything happened): the time and the volume. */
        update_clock();
        if (!dragging)
            read_volume();
        apply_saved();
        char buf[WIN_TRAY_TEXT];
        volume_text(buf, sizeof buf);
        set_item(SLOT_VOLUME, buf);
        update_firewall();
        update_listeners();
        update_links();
        int wait_ms = hurry ? 100 : 1000;
        if (hurry)
            hurry--;

        if (popup_at_start && sent[SLOT_VOLUME][0]) {
            popup_at_start = 0;
            int sw, sh;
            if (gfx_screen_size(&sw, &sh) == 0)
                open_popup(sw - POP_W - 4);
        }

        if (pop_open) {
            struct gfx_event ev;
            gfx_wait_timeout(&pop, &ev, wait_ms);
            if (ev.type == GFX_EVENT_MESSAGE) {
                handle_message(&ev.message);
            } else if (ev.type != GFX_EVENT_TIMEOUT) {
                popup_event(&ev);
            } else {
                draw_popup();                   /* someone else may have changed it */
            }
        } else {
            struct rat_message msg;
            if (sys_receive_timeout(&msg, wait_ms) >= 0)
                handle_message(&msg);
        }
    }
}
