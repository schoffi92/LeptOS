/*
 * soundctl - the sound service from the command line.
 *
 *   soundctl                  the card, the volume, the speaker protection
 *   soundctl protect on|off   the speaker protection (root)
 *   soundctl nodes            the audio graph: its nodes and links
 *   soundctl top [once]       how long the nodes work on each block, and what was
 *                             late when; anew every second until Ctrl+C
 *   soundctl link FROM[:PORT] TO[:PORT]
 *   soundctl unlink FROM[:PORT] TO[:PORT]
 *                             a node's name or number; without ports, all of
 *                             them in turn (left to left, right to right)
 *   soundctl transport [play|stop|rewind|tempo BPM]
 *                             the clock programs that play together share
 *
 * Links and the transport are for members of the group audio (docs/sound.md).
 *
 * The protection's choice is kept in /etc/audio.conf, which audiod reads when it starts.
 * Only root can write there, and audiod takes the switch from root only.
 */

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "audio.h"
#include "audionode.h"

#define CONF AUDIO_CONF_PATH

static int usage(void)
{
    fputs("usage: soundctl [protect on|off | nodes | top [once] | link FROM[:PORT] TO[:PORT] |\n"
          "                 unlink FROM[:PORT] TO[:PORT] | transport [play|stop|rewind|tempo BPM]]\n", stdout);
    return 2;
}

/* The choice into /etc/audio.conf: a new file, renamed over the old one. */
static int save(int on)
{
    unlink(CONF ".new");
    FILE *f = fopen(CONF ".new", "w");
    if (!f)
        return -1;
    fprintf(f, "# Sound (docs/sound.md). Written by soundctl; read when audiod starts.\nprotect %s\n",
            on ? "on" : "off");
    int bad = ferror(f);
    if (fclose(f) != 0 || bad || chmod(CONF ".new", 0644) < 0 || rename(CONF ".new", CONF) < 0) {
        unlink(CONF ".new");
        return -1;
    }
    return 0;
}

static int protect(int on)
{
    int r = audio_set_protection(on);
    if (r == RAT_EPERM) {
        fputs("soundctl: only root may switch the speaker protection\n", stdout);
        return 1;
    }
    if (r < 0) {
        printf("soundctl: no answer from the sound service (%d)\n", r);
        return 1;
    }
    if (save(on) < 0) {
        perror("soundctl: switched, but only until the next start: " CONF);
        return 1;
    }
    printf("speaker protection: %s\n", on ? "on" : "OFF. Loud or faulty sound can now damage a speaker");
    return 0;
}

/* ---- The graph ------------------------------------------------------------- */

static struct audio_graph graph;

static int failed(const char *what, int r)
{
    printf("soundctl: %s: %s\n", what,
           r == RAT_EPERM ? "not allowed (are you in the group audio? is it your node?)"
         : r == RAT_ELOOP ? "that would close a loop"
         : r == RAT_EEXIST ? "they are linked already"
         : r == RAT_EINVAL ? "there is no such port or link"
         : r == RAT_EFULL ? "too many links"
         : r == RAT_ENOENT ? "no such node, or no sound service" : "the sound service failed");
    return 1;
}

static const struct audio_graph_node *by_id(uint32_t id)
{
    for (uint32_t i = 0; i < graph.nodes; i++)
        if (graph.node[i].id == id)
            return &graph.node[i];
    return 0;
}

static int nodes(void)
{
    int r = audio_get_graph(&graph);
    if (r < 0)
        return failed("nodes", r);
    for (uint32_t i = 0; i < graph.nodes; i++) {
        const struct audio_graph_node *n = &graph.node[i];
        if (n->uid == AUDIO_SYSTEM)
            printf(n->delay || n->late ? "%u  %s  %u in, %u out, system, delay %u frames, late %u\n"
                                       : "%u  %s  %u in, %u out, system\n",
                   n->id, n->name, n->ins, n->outs, n->delay, n->late);
        else
            printf("%u  %s  %u in, %u out, uid %u, delay %u frames, late %u\n", n->id, n->name,
                   n->ins, n->outs, n->uid, n->delay, n->late);
    }
    for (uint32_t i = 0; i < graph.links; i++) {
        const struct audio_graph_link *l = &graph.link[i];
        const struct audio_graph_node *a = by_id(l->from), *b = by_id(l->to);
        if (a && b)
            printf("%s:%u -> %s:%u\n", a->name, l->out, b->name, l->in);
    }
    return 0;
}

/* ---- top ---------------------------------------------------------------------- */

/* A line, put together and then printed as a whole. */
static char line[160];

/* `text` in a column `width` wide, at its left or right end. */
static void column(const char *text, int width, int right)
{
    int gap = width;
    size_t at = strlen(line);
    for (const char *c = text; *c; c++)
        gap -= ((unsigned char)*c & 0xC0) != 0x80;      /* characters, not bytes */
    if (gap < 0)
        gap = 0;
    if (at + strlen(text) + (size_t)gap >= sizeof line)
        return;
    memset(line + at, ' ', (size_t)gap + strlen(text));
    memcpy(line + at + (right ? gap : 0), text, strlen(text));
    line[at + (size_t)gap + strlen(text)] = 0;
}

static void end_line(void)
{
    printf("%s\n", line);
    line[0] = 0;
}

static const char *ago(int64_t now, int64_t then)
{
    static char text[32];
    int64_t s = (now - then) / 1000000000;
    if (then == 0)
        return "never";
    snprintf(text, sizeof text, s < 120 ? "%ld s ago" : "%ld min ago", (long)(s < 120 ? s : s / 60));
    return text;
}

/* A time in per cent of a block's. */
static const char *share(uint32_t us, const struct audio_top *t)
{
    static char text[16];
    uint64_t block = (uint64_t)t->block * 1000000 / t->rate;
    uint64_t p = ((uint64_t)us * 1000 / block + 5) / 10;
    snprintf(text, sizeof text, "%lu%%", p > 9999 ? 9999ul : (unsigned long)p);
    return text;
}

static void top_line(const char *name, uint32_t average, uint32_t most, const char *late, const char *when,
                     const struct audio_top *t)
{
    column(name, 16, 0);
    column(share(average, t), 7, 1);
    column(share(most, t), 7, 1);
    column(late, 8, 1);
    column(when, 13, 1);
    end_line();
}

static int top(int once)
{
    static struct audio_top t;
    for (;;) {
        int r = audio_get_top(&t);
        if (r < 0)
            return failed("top", r);
        if (!once)
            printf("\033[H\033[J");
        if (!t.rate) {
            fputs("no sound card\n", stdout);
        } else {
            uint64_t block = (uint64_t)t.block * 10000 / t.rate, ahead = (uint64_t)t.ahead * 10000 / t.rate;
            printf("blocks of %lu.%lu ms, %lu.%lu ms kept ready, %u dropouts\n\n",
                   block / 10, block % 10, ahead / 10, ahead % 10, t.dropouts);
            column("NODE", 16, 0);
            column("TIME", 7, 1);
            column("MOST", 7, 1);
            column("LATE", 8, 1);
            column("LAST", 13, 1);
            end_line();
            top_line("audiod", t.average, t.most, "", "", &t);
            for (uint32_t i = 0; i < t.nodes; i++) {
                char late[16];
                snprintf(late, sizeof late, "%u", t.node[i].late);
                top_line(t.node[i].name, t.node[i].average, t.node[i].most, late,
                         ago(t.now, t.node[i].last_late), &t);
            }
            if (t.events)
                printf("\n");
            for (uint32_t i = 0; i < t.events; i++) {
                column(ago(t.now, t.event[i].time), 13, 1);
                column(t.event[i].id ? "  " : "  the card had nothing to play", 0, 0);
                column(t.event[i].name, 0, 0);
                column(t.event[i].id ? " was late" : "", 0, 0);
                end_line();
            }
        }
        if (once)
            return 0;
        fflush(stdout);
        sleep(1);
    }
}

/* Digits -> *v; 0 if it is anything else. */
static int number(const char *s, uint32_t *v)
{
    uint32_t n = 0;
    if (!*s)
        return 0;
    for (; *s; s++) {
        if (*s < '0' || *s > '9' || n > 100000000)
            return 0;
        n = n * 10 + (uint32_t)(*s - '0');
    }
    *v = n;
    return 1;
}

/* "NAME", "NAME:PORT", "NUMBER:PORT" -> the node; *port -1: none given. */
static const struct audio_graph_node *end_of(char *text, int *port)
{
    const struct audio_graph_node *found = 0;
    uint32_t v;
    *port = -1;
    for (char *c = text; *c; c++)
        if (*c == ':') {
            *c = 0;
            if (!number(c + 1, &v) || v >= AUDIO_PORTS_MAX) {
                printf("soundctl: %s: not a port\n", c + 1);
                return 0;
            }
            *port = (int)v;
            break;
        }
    if (number(text, &v)) {
        found = by_id(v);
    } else {
        for (uint32_t i = 0; i < graph.nodes; i++)
            if (!strcmp(graph.node[i].name, text)) {
                if (found) {
                    printf("soundctl: %s: several nodes have this name; use the number (soundctl nodes)\n", text);
                    return 0;
                }
                found = &graph.node[i];
            }
    }
    if (!found)
        printf("soundctl: %s: no such node (soundctl nodes)\n", text);
    return found;
}

static int set_links(int on, char *from, char *to)
{
    int out, in, r = audio_get_graph(&graph);
    if (r < 0)
        return failed(on ? "link" : "unlink", r);
    const struct audio_graph_node *a = end_of(from, &out), *b = a ? end_of(to, &in) : 0;
    if (!b)
        return 1;
    uint32_t n = 1;
    if (out < 0 && in < 0)
        n = a->outs < b->ins ? a->outs : b->ins;
    if (!n)
        return failed(on ? "link" : "unlink", RAT_EINVAL);
    uint32_t o = out < 0 ? 0 : (uint32_t)out, i = in < 0 ? 0 : (uint32_t)in;
    for (uint32_t k = 0; k < n; k++) {
        r = on ? audio_link(a->id, o + k, b->id, i + k) : audio_unlink(a->id, o + k, b->id, i + k);
        if (r < 0)
            return failed(on ? "link" : "unlink", r);
    }
    return 0;
}

static int transport(int argc, char **argv)
{
    struct audio_transport t;
    uint32_t command = AUDIO_T_GET, value = 0;
    if (argc == 2 && !strcmp(argv[1], "play"))
        command = AUDIO_T_PLAY;
    else if (argc == 2 && !strcmp(argv[1], "stop"))
        command = AUDIO_T_STOP;
    else if (argc == 2 && !strcmp(argv[1], "rewind"))
        command = AUDIO_T_LOCATE;
    else if (argc == 3 && !strcmp(argv[1], "tempo") && number(argv[2], &value) &&
             value >= AUDIO_TEMPO_MIN / 1000 && value <= AUDIO_TEMPO_MAX / 1000)
        command = AUDIO_T_TEMPO;
    else if (argc != 1)
        return usage();
    int r = audio_transport(command, (uint64_t)value * 1000, &t);
    if (r < 0)
        return failed("transport", r);
    printf("%s, frame %lu, %u.%03u beats a minute\n", t.playing ? "playing" : "stopped",
           t.position, t.tempo / 1000, t.tempo % 1000);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc == 2 && !strcmp(argv[1], "nodes"))
        return nodes();
    if (argc >= 2 && !strcmp(argv[1], "top") && (argc == 2 || (argc == 3 && !strcmp(argv[2], "once"))))
        return top(argc == 3);
    if (argc == 4 && (!strcmp(argv[1], "link") || !strcmp(argv[1], "unlink")))
        return set_links(argv[1][0] == 'l', argv[2], argv[3]);
    if (argc >= 2 && !strcmp(argv[1], "transport"))
        return transport(argc - 1, argv + 1);
    if (argc == 3 && !strcmp(argv[1], "protect")) {
        if (!strcmp(argv[2], "on") || !strcmp(argv[2], "off"))
            return protect(argv[2][1] == 'n');
        return usage();
    }
    if (argc != 1)
        return usage();
    struct audio_info i;
    if (audio_peek_info(&i) < 0) {
        fputs("soundctl: the sound service is not running\n", stdout);
        return 1;
    }
    if (i.device[0])
        printf("card: %s, %u Hz\n", i.device, i.rate);
    else
        fputs("card: none\n", stdout);
    printf("playing: %u stream%s\n", i.streams, i.streams == 1 ? "" : "s");
    printf("volume: %u%%\n", (i.master_volume * 100 + AUDIO_VOLUME_UNITY / 2) / AUDIO_VOLUME_UNITY);
    printf("speaker protection: %s\n", i.protection ? "on" : "OFF");
    return 0;
}
