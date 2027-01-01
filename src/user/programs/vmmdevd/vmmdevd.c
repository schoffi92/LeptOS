/*
 * vmmdevd: the driver for VirtualBox's guest device, VMMDev (rat/vmmdev.h).
 * The kernel starts it when the device is there: main(the request port,
 * the IRQ), with the VMMDev memory (BAR1) mapped at VMMDEV_MEMORY_VBASE.
 *
 * Start-up tells VirtualBox who we are (ReportGuestInfo), which events
 * should interrupt us (the filter), and what we can do (capabilities).
 * Then it waits for its IRQ: VirtualBox sets have_events in the VMMDev
 * memory, and AcknowledgeEvents returns the pending events and clears
 * them.
 *
 * Requests are built in one page of DMA memory (uncached, physically
 * contiguous) and sent by writing its physical address to the port.
 * VirtualBox handles a request before the write returns.
 *
 * The screen follows the VM window: when the window changes size (with
 * View > Auto-resize Guest Display on, or VBoxManage setvideomodehint),
 * VirtualBox raises a display change event; GetDisplayChangeRequest2 then
 * says the size it would like, and the display server switches to it as
 * for any mode change (gfx_set_screen_mode; root may). The size is not
 * saved anywhere: the last change wins.
 *
 * Mouse integration: SetMouseStatus says we take absolute positions. While
 * the host wants them (its "mouse integration" is on), each position event
 * becomes GetMouseStatus and a WIN_POINTER call to the display server, so
 * the pointer is where the host's mouse is over the window, with no
 * capture. The buttons and wheel still come from the PS/2 mouse, which
 * VirtualBox keeps in step.
 *
 * A game holding the pointer (WIN_CAPTURE_RELATIVE) wants movements, not
 * places: the display server's reply says the pointer is captured, and we
 * tell VirtualBox we cannot take absolute positions. It then captures the
 * host's mouse (after a click into the VM window; the host key lets go)
 * and sends plain PS/2 movements. Meanwhile we ask the display every
 * RELATIVE_POLL_MS whether the capture is over, and then take absolute
 * positions again.
 */

#include "rat.h"
#include "io.h"
#include "gfx.h"
#include <rat/vmmdev.h>
#include <rat/window.h>

#define VMMDEV_MEMORY_VBASE 0x40000000

static uint16_t port;
static uint8_t irq;
static volatile struct vmmdev_memory *mem;
static uint8_t *page;                   /* the request page */
static uint32_t page_phys;

/* Send the request at the start of the page; VirtualBox's rc. */
static int32_t request(uint32_t type, uint32_t size)
{
    struct vmmdev_header *h = (struct vmmdev_header *)page;
    h->size = size;
    h->version = VMMDEV_REQUEST_VERSION;
    h->type = type;
    h->rc = VMMDEV_RC_PENDING;
    h->reserved1 = 0;
    h->requestor = 0;
    __asm__ volatile("" ::: "memory");
    outl(port + VMMDEV_PORT_REQUEST, page_phys);
    __asm__ volatile("" ::: "memory");
    return h->rc;
}

/* A page-sized scratch request of type T, zeroed. */
#define NEW(T) ((T *)memset(page, 0, sizeof(T)))

static int32_t set_mask(uint32_t type, uint32_t or_mask, uint32_t not_mask)
{
    struct vmmdev_mask *m = NEW(struct vmmdev_mask);
    m->or_mask = or_mask;
    m->not_mask = not_mask;
    return request(type, sizeof *m);
}

/* The events VirtualBox has for us; 0 if none or the request failed. */
static uint32_t take_events(void)
{
    struct vmmdev_events *e = NEW(struct vmmdev_events);
    if (request(VMMDEV_REQ_ACKNOWLEDGE_EVENTS, sizeof *e) != 0)
        return 0;
    return e->events;
}

/* The size the host would like, answering its event if `ack`. 0 if none
   or the request failed. */
static int display_request(int ack, uint32_t *w, uint32_t *h)
{
    struct vmmdev_display_change2 *d = NEW(struct vmmdev_display_change2);
    d->event_ack = ack ? 1 : 0;
    if (request(VMMDEV_REQ_GET_DISPLAY_CHANGE_REQ2, sizeof *d) != 0)
        return 0;
    if (d->display != 0 || d->xres == 0 || d->yres == 0)
        return 0;                       /* another screen, or "no change" */
    *w = d->xres;
    *h = d->yres;
    return 1;
}

/* Switch the display to w x h. The display server may not be up yet at
   boot: it is asked again for a while. */
static void follow(uint32_t w, uint32_t h)
{
    static int refused;
    int r = -1;
    for (int tries = 0; tries < 100; tries++) {
        r = gfx_set_screen_mode((int)w, (int)h);
        if (r != RAT_ENOPROC && r != RAT_ENOENT)
            break;
        sys_sleep(100);                 /* no display server yet */
    }
    if (r == 0) {
        rat_printf("vmmdevd: the host asks for %ux%u: done\n", w, h);
        refused = 0;
    } else if (!refused) {
        /* The fb backend has one mode: say so once, not for every resize. */
        rat_printf("vmmdevd: the host asks for %ux%u: the display cannot (%d)\n", w, h, r);
        refused = 1;
    }
}

/* The host's mouse features, and where its mouse is; -1 if the request
   failed. */
static int mouse_status(uint32_t *features, int32_t *x, int32_t *y)
{
    struct vmmdev_mouse_status *m = NEW(struct vmmdev_mouse_status);
    if (request(VMMDEV_REQ_GET_MOUSE_STATUS, sizeof *m) != 0)
        return -1;
    *features = m->features;
    *x = m->x;
    *y = m->y;
    return 0;
}

static int64_t display_pid = -1;
static int absolute;                    /* the host wants absolute positions */
static int relative;                    /* we told the host: no absolute (a capture) */

#define RELATIVE_POLL_MS 250

/* Absolute positions on (we take them) or off (a game holds the pointer). */
static void say_absolute(int on)
{
    struct vmmdev_mouse_status *ms = NEW(struct vmmdev_mouse_status);
    ms->features = (on ? VMMDEV_MOUSE_GUEST_CAN_ABSOLUTE : 0) | VMMDEV_MOUSE_NEW_PROTOCOL;
    request(VMMDEV_REQ_SET_MOUSE_STATUS, sizeof *ms);
    relative = !on;
    rat_printf("vmmdevd: %s\n", on ? "the capture is over: absolute positions again"
                                    : "a window holds the pointer: relative movements");
}

/* Tell the display where the host's mouse is (or, with WIN_POINTER_QUERY
   for both, only ask); whether a window holds the pointer, -1 if the
   display is not there. */
static int pointer_to(uint32_t x, uint32_t y)
{
    if (display_pid < 0)
        display_pid = sys_lookup("display");
    if (display_pid < 0)
        return -1;                      /* not up yet: the next event will do */
    struct win_pointer_request q = { .op = WIN_POINTER, .x = x, .y = y };
    struct win_pointer_reply r = { 0 };
    if (sys_call((uint64_t)display_pid, &q, sizeof q, &r, sizeof r) < 0) {
        display_pid = -1;               /* it went away: look it up again */
        return -1;
    }
    return r.captured != 0;
}

static uint32_t range(int32_t v)
{
    return (uint32_t)(v < 0 ? 0 : v > VMMDEV_MOUSE_RANGE ? VMMDEV_MOUSE_RANGE : v);
}

static void on_mouse(void)
{
    uint32_t features;
    int32_t x, y;
    if (mouse_status(&features, &x, &y) != 0)
        return;
    int wants = (features & VMMDEV_MOUSE_HOST_WANTS_ABSOLUTE) != 0;
    if (wants != absolute) {
        absolute = wants;
        rat_printf("vmmdevd: mouse integration %s\n", absolute ? "on" : "off");
    }
    if (absolute && !relative && pointer_to(range(x), range(y)) == 1)
        say_absolute(0);
}

/* While relative: is the capture over? */
static void check_capture(void)
{
    if (relative && pointer_to(WIN_POINTER_QUERY, WIN_POINTER_QUERY) == 0)
        say_absolute(1);
}

static void on_events(uint32_t events)
{
    uint32_t w, h;
    if ((events & VMMDEV_EVENT_DISPLAY_CHANGE_REQUEST) && display_request(1, &w, &h))
        follow(w, h);
    if (events & (VMMDEV_EVENT_MOUSE_POSITION_CHANGED | VMMDEV_EVENT_MOUSE_CAPABILITIES_CHANGED))
        on_mouse();
    uint32_t known = VMMDEV_EVENT_DISPLAY_CHANGE_REQUEST | VMMDEV_EVENT_MOUSE_POSITION_CHANGED |
                     VMMDEV_EVENT_MOUSE_CAPABILITIES_CHANGED;
    if (events & ~known)
        rat_printf("vmmdevd: events %08x\n", events);
}

static int start(void)
{
    if (mem->version != VMMDEV_MEMORY_VERSION || mem->size < 16) {
        rat_printf("vmmdevd: unknown VMMDev memory (version %u, size %u)\n", mem->version, mem->size);
        return -1;
    }
    struct rat_dma dma;
    if (sys_dma_alloc(4096, &dma) != 0 || dma.paddr + 4096 > 0x100000000ull) {
        print("vmmdevd: no request memory below 4 GiB\n");
        return -1;
    }
    page = (uint8_t *)dma.vaddr;
    page_phys = (uint32_t)dma.paddr;

    struct vmmdev_guest_info *gi = NEW(struct vmmdev_guest_info);
    gi->interface_version = VMMDEV_VERSION;
    gi->os_type = VMMDEV_OSTYPE_OTHER | VMMDEV_OSTYPE_X64;
    int32_t rc = request(VMMDEV_REQ_REPORT_GUEST_INFO, sizeof *gi);
    if (rc != 0) {
        rat_printf("vmmdevd: VirtualBox refused the guest info (rc %d)\n", rc);
        return -1;
    }
    rc = set_mask(VMMDEV_REQ_CTL_GUEST_FILTER_MASK,
                  VMMDEV_EVENT_DISPLAY_CHANGE_REQUEST | VMMDEV_EVENT_MOUSE_POSITION_CHANGED |
                  VMMDEV_EVENT_MOUSE_CAPABILITIES_CHANGED, 0);
    int32_t rc2 = set_mask(VMMDEV_REQ_SET_GUEST_CAPABILITIES, VMMDEV_GUEST_SUPPORTS_GRAPHICS, 0);
    /* Absolute positions, as events (Linux's vboxguest sends these two). */
    struct vmmdev_mouse_status *ms = NEW(struct vmmdev_mouse_status);
    ms->features = VMMDEV_MOUSE_GUEST_CAN_ABSOLUTE | VMMDEV_MOUSE_NEW_PROTOCOL;
    int32_t rc3 = request(VMMDEV_REQ_SET_MOUSE_STATUS, sizeof *ms);
    rat_printf("vmmdevd: guest info sent; events filter rc %d, graphics capability rc %d, "
               "absolute mouse rc %d, IRQ %u\n", rc, rc2, rc3, irq);
    return 0;
}

#define POLL_MS 10      /* looking for events while no interrupt has come */

int main(uint64_t arg0, uint64_t arg1)
{
    port = (uint16_t)arg0;
    irq = (uint8_t)arg1;
    mem = (volatile struct vmmdev_memory *)VMMDEV_MEMORY_VBASE;
    if (start() != 0)
        return 1;

    /* An event may be pending from before we listened. */
    if (mem->have_events)
        on_events(take_events());

    /* Until the first interrupt, look for events every POLL_MS as well: a
       UEFI firmware may leave the chipset's PCI interrupt router unset
       (VirtualBox with ICH9 does), and then the IRQ line never fires: no
       mouse integration, no resizing with the window. */
    int irq_seen = 0;
    for (;;) {
        struct rat_message m;
        int64_t from = relative ? sys_receive_timeout(&m, irq_seen ? RELATIVE_POLL_MS : POLL_MS)
                     : irq_seen ? sys_receive(&m) : sys_receive_timeout(&m, POLL_MS);
        check_capture();
        if (from == RAT_ETIMEOUT) {
            if (mem->have_events) {
                uint32_t events = take_events();
                if (events)
                    on_events(events);
            }
            continue;
        }
        if (from != RAT_KERNEL_PID || m.type != RAT_MSG_IRQ)
            continue;
        irq_seen = 1;
        /* The line may be shared: only if VirtualBox says it is ours. */
        if (mem->have_events) {
            uint32_t events = take_events();
            if (events)
                on_events(events);
        }
        sys_irq_ack(irq);
    }
}
