# The display: drivers, screen modes, settings

The display server (`src/user/programs/display/`) owns the screen. It
composes every window into a back buffer in ordinary memory and copies the
changed rectangle to the screen through a **backend**: the driver for one
kind of hardware. The rest of the server never touches the hardware.

## How the screen is handed over

GRUB sets a 1024x768x32 framebuffer (VBE on BIOS, GOP on UEFI) because the
kernel's Multiboot2 header asks for it. The kernel draws its boot console
there. When booting is done it starts the display server and gives it:

- the framebuffer, mapped at `DISPLAY_FB_ADDRESS`;
- the graphics card, if it found one (PCI class 03, VGA-compatible): its
  memory BARs mapped at `DISPLAY_BAR_ADDRESS(i)` (video memory, which is
  prefetchable, write-combining; registers cache-disabled), and the ports
  of its I/O BARs opened;
- one read-only page describing both, `struct display_boot`
  (`src/include/rat/display.h`).

The kernel log shows what it found:

    Graphics card 15ad:0405 at 00:02.0
      BAR0: ports d010, 16 ports
      BAR1: memory e0000000, 65536 KiB, prefetchable
      BAR2: memory f0000000, 2048 KiB

Video memory, the framebuffer included, is mapped write-combining: the
kernel points PAT entry 1 at WC at boot, and its log says so (`video memory
write-combining (PAT)`). Writes then go out in bursts without sitting in
the cache, which on real hardware would show late.

If the kernel panics while the display server owns the screen, it takes the
screen back and draws the panic there. For an SVGA card it first turns SVGA
mode off, so the card shows GRUB's mode again (`console_reclaim`). A
backend that changes the picture's size inside the boot framebuffer (the
Intel one) tells the kernel the new size with `SYS_DISPLAY_GEOMETRY`, so
the panic is drawn to fit; only the display server may call it.

## Backends

`gpu.h` is the interface. `gpu_init` asks each backend in turn whether the
card is its own (`probe`) and starts the first that says yes (`init`):

| Backend | Hardware | Modes | Cursor |
|---|---|---|---|
| `svga.c` | VMware SVGA II, VirtualBox's VMSVGA (15AD:0405) | 640x480 to 3840x2160, those that fit | hardware (alpha) |
| `intel.c` | Intel display 7 to 10 (Haswell to Comet Lake, Apollo and Gemini Lake) and 12, 13 (Tiger, Rocket, Alder, Raptor Lake) | up to the firmware's mode, scaled | the cursor plane, if the firmware set it up |
| `fb.c` | any: the framebuffer GRUB set | one: GRUB's | drawn by the server |

They are asked in that order: `svga`, `intel`, `fb`.

A backend fills only what its hardware can do. A NULL hook means "no":

| Hook | |
|---|---|
| `probe(boot)`, `init(boot)` | is the card ours; take it over, at the boot size if it can |
| `width()`, `height()` | the mode it is in |
| `modes(out, max)` | the modes it can set, smallest first |
| `set_mode(w, h)` | switch; on failure the old mode stays |
| `present(image, stride, x, y, w, h)` | copy a rectangle of the back buffer to the screen |
| `cursor_image(argb, w, h, hx, hy)`, `cursor_move(x, y, visible)` | a cursor the hardware draws over the picture |

### VMware SVGA II

The card's registers are behind an index and a value port (BAR0). Its video
memory is BAR1, and its command FIFO, a ring of 32-bit words, is BAR2. The
numbers are in `src/include/rat/svga.h`.

1. Write `SVGA_ID_2` to `ID` and read it back: the card speaks version 2.
2. Set up the FIFO (`MIN`, `MAX`, `NEXT_CMD`, `STOP`) and write
   `CONFIG_DONE`.
3. Set `WIDTH`, `HEIGHT` and `BITS_PER_PIXEL`, then `ENABLE`. The card then
   says where the picture starts (`FB_OFFSET`) and its pitch
   (`BYTES_PER_LINE`).

In SVGA mode the card redraws only what it is told to. `present` copies the
rectangle into video memory and puts an `UPDATE x y w h` command into the
FIFO. When the FIFO is full, `SYNC` asks the card to catch up, and `BUSY`
says when it has. The cursor is defined with `DEFINE_ALPHA_CURSOR` and moved
through the FIFO's cursor registers (`CURSOR_BYPASS_3`), so a mouse move
redraws nothing.

In VirtualBox: Settings, Display, Graphics Controller **VMSVGA**, with
enough video memory for the largest mode wanted (64 MB is plenty for
2560x1600). With the default VBoxVGA, LeptOS runs on the `fb` backend at
1024x768.

### Intel integrated graphics

`intel.c` drives these; the device ids are in its table:

| Display | Processors | Sold as |
|---|---|---|
| 7 | Haswell (4th generation) | HD 4200 to 4600, HD 5000, Iris 5100, Iris Pro 5200 |
| 8 | Broadwell (5th) | HD 5300, 5500, 5600, 6000, Iris 6100, Iris Pro 6200 |
| 9 | Skylake, Kaby Lake, Coffee Lake, Whiskey Lake, Comet Lake (6th to 10th); Apollo Lake | HD 510 to 530, Iris 540 to 580, HD and UHD 610 to 630, Iris Plus 640 to 655; HD 500, 505 |
| 10 | Gemini Lake | UHD 600, 605 |
| 12, 13 | Tiger Lake, Rocket Lake, Alder Lake, Raptor Lake (11th to 14th) | UHD 700s, Iris Xe |

Others, such as Ivy Bridge (HD 4000), the Cherry Trail and Braswell Atoms
(HD 400) and Ice Lake, run on `fb.c`. There is no 3D acceleration on any
of them: OpenGL is drawn by the processor.

It was written without an Intel machine to try it on. So it starts from
what the firmware (GOP or VBE) left running and changes as little as it
can. Setting a mode from nothing means clocks, the port's PHY, DisplayPort
link training and a laptop panel's power sequence, and a wrong guess there
leaves a black screen. It never does that. The register numbers are in
`src/include/rat/intel_gpu.h`, each checked against the Linux i915 driver.
Broadwell's and Skylake's were also checked against Intel's Programmer's
Reference Manuals (Broadwell volumes 2c, 11 and 14; Kaby Lake 2c and 12;
Skylake 12). Haswell's volume could not be fetched, so what only Haswell
has rests on i915 alone.

What the firmware left, in the order the picture travels:

| Stage | Registers | |
|---|---|---|
| plane 1 of pipe P | `PLANE_CTL`, `PLANE_STRIDE`, `PLANE_SIZE`, `PLANE_SURF` | reads the picture from graphics memory |
| pipe P | `PIPESRC`, scalers `PS_*` | blends the planes and the cursor; may stretch the picture |
| transcoder P | `TRANSCONF`, `TRANS_HTOTAL`, `TRANS_VTOTAL` | sends it out with the monitor's timing |
| port | `TRANS_DDI_FUNC_CTL` | which port (DDI A..C, Type-C TC1..TC6), and HDMI, DVI or DisplayPort |

What differs on the older ones:

| | Display 7, 8 | Display 9, 10 |
|---|---|---|
| laptop panel | a transcoder of its own, EDP, fed by any pipe | the same |
| primary plane | an older one: the stride in bytes, no size (it fills `PIPESRC`) | as display 12 |
| stretching | the pipe's panel fitter, `PF_*` | `PS_*`, one on pipe C; screens up to 4096 wide |
| cursor's buffer | fixed; `WM0_PIPE` and the low-power levels in use must count the cursor | `CUR_BUF_CFG`, `CUR_WM` |
| AUX | clock divider: the firmware's, else the usual ones; ports B to D in the PCH | as display 12 |
| GTT | Haswell: 32-bit entries from 2 MiB; a flush after a change | a flush, except Apollo and Gemini Lake |

Haswell can feed a laptop's panel on a path past the panel fitter. If the
firmware chose that, there is one mode: changing the path means stopping
the pipe.

Rules that come from the manuals:

- The scaler, the pipe's source and the plane take new values at the end of
  a frame, each by itself. A mode switch is written in the upper half of a
  frame (`PIPE_SCANLINE`), so all of it lands in the same one.
- The bars beside a stretched picture are equal, and never one pixel wide:
  1280x720 on a 1366x768 panel fills it.
- No scaling of an interlaced screen, or of one larger than 4096.
- The cursor's GTT entries are followed by two spare ones.
- While a panel refreshes itself (SRD, PSR), its AUX channel is left alone.
- A clock is held on for GMBUS, and on Haswell's and Broadwell's U and Y
  processors for the PCH's AUX channels too.

**Start-up, reading only.** It finds the one running transcoder (enabled
and running; a laptop's panel first), reads its pipe and primary plane, and checks the plane is
GRUB's framebuffer: XRGB 8888, linear, the same size and pitch, and its
surface where GRUB's framebuffer is in the aperture (BAR2, a window onto
graphics memory). If anything differs, it logs why and `fb.c` takes the
screen, with no register written. Its log, line by line, is the first
thing to read on a real machine (below).

**The monitor.** It then asks the monitor for its EDID (`lib/edid.c`
parses it). DisplayPort monitors and a laptop's eDP panel answer on the
port's AUX channel (I2C over AUX). HDMI and DVI answer on GMBUS, the
display's I2C, on the port's pin pair; the others are tried if it is
silent. Neither changes the picture. The log shows the monitor's name,
native mode and modes.

**Screen modes** never change what the monitor gets. The transcoder keeps
sending the firmware's ("native") mode, and a smaller picture is stretched
up to it by a pipe scaler, keeping its shape (bars where it does not fill).
A switch writes the scaler (control, window position, window size),
`PIPESRC`, the plane's stride and size, and `PLANE_SURF` last, which makes
the plane take it all at the next frame. Back to native turns the scaler
off. The modes offered are the monitor's, the usual sizes, native and the
current one: no larger than native, and fitting in the firmware's surface,
since the picture stays there.

GRUB asks for 1024x768. On a 1920x1080 panel the firmware then often
stretches a 1024x768 surface itself, which leaves only the modes up to
1024x768. The boot entry **"LeptOS, the firmware's screen mode (UEFI)"**
keeps the firmware's own mode (GRUB's `gfxpayload=keep`), usually the
native one, so every mode up to it is offered. It is for UEFI only: with a
BIOS it would be text mode.

**The cursor** is the pipe's cursor plane, 64x64 ARGB. Its picture is in
DMA memory, given a graphics address by four GTT entries (and two spare
ones) near the top of the aperture that nothing uses, and read back through the aperture before
the plane is pointed at it. A plane also needs its share of the display
buffer (`CUR_BUF_CFG`) and its watermarks (`CUR_WM`). The backend does not
program those, because a wrong guess disturbs the whole screen. It uses
the cursor only if the firmware set them up; otherwise the display server
draws the pointer, as with `fb.c`.

#### The first boot on an Intel machine

1. Write `build/ratkernel.iso` to a USB stick (on Windows, Rufus in "DD
   image" mode; on Linux, `dd`).
2. Boot it. With UEFI (Secure Boot off: `docs/install.md`), choose
   "LeptOS, the firmware's screen mode (UEFI)"; with a BIOS or CSM,
   "LeptOS". A USB keyboard and mouse work through LeptOS's xHCI driver
   (`docs/usb.md`).
3. Log in and open the journal, or `logcat` in a terminal. The display
   server's lines start with `[display]`. A good boot reads like this:

        [display] graphics card 8086:46a6
        [display] intel: Alder Lake-P, display version 13, device 46a6
        [display] intel: power wells 000003ff, on: PW1 PW2 PW3 PW4 PW5
        [display] intel: transcoder A: TRANSCONF c0000000
        [display] intel: pipe A: 1920x1080 sent (total 2200x1125), PIPESRC 1920x1080
        [display] intel: plane 1: PLANE_CTL 84000000, 1920x1080 at 0,0, pitch 7680, ...
        [display] intel: the plane is the boot framebuffer: driving it
        [display] intel: transcoder A drives port A as DisplayPort (...)
        [display] intel: monitor (EDID 1.4 over AUX A): ..., native 1920x1080 at 60 Hz
        [display] backend intel, 1920x1080

4. Try the Display settings: switch to 1280x720 and keep it, then back.
   The picture should fill the screen at both.
5. Send back the `[display]` lines, and what the screen did. If it says
   "left to the fb backend", the line before says why; if the cursor line
   says "drawn in software", that is expected on most machines.

A framebuffer above 4 GiB, where newer UEFI machines often put the
aperture, is outside the kernel's direct map. The console then writes to
serial only until the page tables are up, and maps the framebuffer at
`FB_MAP_BASE` (write-combining) right after `vmm_init`. The log says
`Console: framebuffer at ... mapped at ffffa00000000000`. The Tests entry
"Framebuffer mapped as if above 4 GiB" (kernel option `fbmap`) takes the
same path in VirtualBox.

Known risk, untried: the picture glitching for a frame during a mode
switch, if the display server is interrupted for half a frame just then.

## Screen modes at run time

Defined in `src/include/rat/window.h`:

| Call | |
|---|---|
| `WIN_MODES` | the modes the backend can set, and the one it is in. A backend without modes reports one. |
| `WIN_SET_MODE w h` | switch. Allowed to the session's user (the desktop window's owner) and root; anyone else gets `RAT_EPERM`. |
| `WIN_POINTER x y` | put the pointer at a place given as 0..0xFFFF on each axis, scaled to the screen. Root only: VirtualBox's mouse integration (below). |
| `WIN_IDLE` | milliseconds since the last key or mouse movement, for the idle lock. The session's user and root only: `docs/screen_lock.md`. |
| `WIN_LIST` | the windows, the frontmost first: program, user, place, size, state, title. The session's user and root only, never while the password prompt is up or the screen is locked. It only tells: nothing moves or closes another program's window. The `wndls` command: `docs/commands.md`. |
| `WIN_SHOT what shm` | copy the screen, or the active window, into the caller's shared memory, for screenshots. The session's user and root only, never while the password prompt is up: `docs/screenshots.md`. |

A switch makes the new back buffer first, so a mode that fails leaves
everything as it was. Then the windows follow:

- the desktop window, maximised windows, and a plain window that filled
  the usable area (the login screen) get `WIN_EVENT_RESIZE` for the new
  size: libgfx makes them new pixels, and they redraw;
- other windows keep their size, and are moved back on screen if the screen
  shrank from under them (`WIN_EVENT_MOVED`);
- every window gets `WIN_EVENT_SCREEN` with the new usable size.

From C: `gfx_screen_modes`, `gfx_set_screen_mode`, and `WIN_EVENT_SCREEN`
from `gfx_wait` (`docs/gfx_api.md`). From Lua: `gfx.modes()`,
`gfx.setmode(w, h)`, and the `screen` event (gfx 1.4, `docs/lua_api.md`).

## VirtualBox integration (VMMDev)

Every VirtualBox VM has a guest device, VMMDev (PCI 80ee:cafe). The
kernel starts a user-space driver for it, `vmmdevd`, with its request port
(BAR0), its memory (BAR1, mapped at 0x40000000) and its IRQ. The
protocol, after Linux's vboxguest and VirtualBox's `VMMDev.h`, is in
`src/include/rat/vmmdev.h`.

How a request goes out: `vmmdevd` builds it in one page of DMA memory
(below 4 GiB) and writes the page's physical address to the port.
VirtualBox handles it before the write returns, and leaves the result in
the header's `rc`. When something happens the host sets `have_events` in
the VMMDev memory and raises the IRQ; AcknowledgeEvents returns the
pending events and clears them.

At start-up `vmmdevd` reports the guest info, asks for the display change
and mouse events, reports the graphics capability, and says it takes
absolute mouse positions. VirtualBox's log (`VBox.log`) then shows
"Guest Additions information report" and "capability report ...
graphics: yes".

**The screen follows the window.** With View > Auto-resize Guest Display
on, resizing the VM window raises a display change event.
GetDisplayChangeRequest2 gives the size the host would like, and
`vmmdevd` switches to it with `gfx_set_screen_mode`, as root. Any size up
to the backend's maximum works on VMSVGA (the Display settings then list
it among the modes). The size is not saved: the last change wins, and
`~/.config/display` still applies at the next login. A request that comes
before the display server is up is retried. On VBoxVGA (the boot
framebuffer, one mode) it is refused, and the log says so once.

**Mouse integration.** While the host wants absolute positions
(Input > Mouse Integration, on by default), each mouse event becomes
GetMouseStatus and `WIN_POINTER`: the pointer is where the host's mouse
is over the window, with no capture, and moves as a mouse move does
(hover, drags, grabs). Buttons and the wheel still come from the PS/2
mouse; VirtualBox sends them there. The log says `mouse integration on`
or `off` when the host changes its mind; when off, the PS/2 mouse moves
the pointer as before.

**A game holding the pointer.** While a window holds the pointer
(`WIN_CAPTURE_RELATIVE`: a game's mouse look, `docs/gfx_api.md`), places
make no sense. The display's answer to `WIN_POINTER` says so, and vmmdevd
tells VirtualBox it cannot take absolute positions any more (the log:
`a window holds the pointer: relative movements`). VirtualBox then
captures the host's mouse at the next click into the VM window (the host
key lets it go again) and sends plain movements. vmmdevd asks the display
every quarter second whether the hold is over, and then takes absolute
positions again. Until it switches, places that still come are turned
into movements (the simulator's mouse works that way throughout).

## Holding the pointer

`WIN_CAPTURE` (`gfx_capture_pointer`) is for games. `WIN_CAPTURE_HIDE`
hides the pointer over the window's content. `WIN_CAPTURE_RELATIVE`
holds it: the pointer stays where it is, hidden, and every movement,
button and wheel notch goes to that window, the movements as `dx`, `dy`.
Only the focused window may hold it. The server lets go when the window
loses the focus (Alt-Tab), is minimised or closes, the screen locks, the
password prompt comes up, or a Super key is pressed, which is always
the user's way out; the window gets `WIN_EVENT_CAPTURE` and may ask again
(SDL does at the next click). `WIN_WARP` puts the pointer at a place in
the focused window. `WIN_TITLE` gives a window another title. The grab of the lock and
the login screen (`WIN_GRAB`, root only) is a different thing: it keeps all
input for one window, and no other window is drawn meanwhile.

One user's session has the screen: the owner of the desktop window. Only the
user the greeter named at the login (`WIN_LOGIN`, root only) may open that
window, and there is one. Of the 32 windows the last two are root's, so the
screen can always lock.

Test by hand, in the VirtualBox window: resize it, and move the mouse in
and out of it. Scripted, from the host:
`VBoxManage controlvm <vm> setvideomodehint 1280 800 32` asks for a size,
and the COM API's `IMouse.PutMouseEventAbsolute` moves and clicks the
host's mouse over the VM.

## The Display settings

Settings > Display (Super+I, or the desktop's right-click menu), or the
desktop's Display icon, runs `/bin/displayset`.
It shows the form `/usr/share/forms/display.ui` with the modes the display
offers. Saving switches at once and asks "Keep this resolution?". Without an
answer within 15 seconds, the old mode comes back, so a mode the monitor
cannot show fixes itself.

The form also sets the idle lock, "Lock after idle minutes" (key
`lock_after`, 0 = never: `docs/screen_lock.md`). A screen with one mode
still shows the form, for that.

Where a mode is kept (`lib/displaycfg.c`, keys `width` and `height`):

| File | Applied by | When |
|---|---|---|
| `~/.config/display` | the desktop | at every login; the Display settings write it |
| `/etc/display` | the greeter | when it shows the login screen (root writes it by hand) |

When a session ends, the display server goes back to the login screen's
mode: `/etc/display`'s if it was set, otherwise the boot mode.

## Tests

- `modetest`, at the end of the boot (in the tests pack's `sbin`), lists the
  modes and switches to 800x600 and 1280x1024 and back. At each step it
  checks the reply, `WIN_MODES`, `WIN_SCREEN` and its window's
  `WIN_EVENT_SCREEN`. It also checks that a window off the shrunk screen
  came back, that an impossible mode is refused, and that `displaycfg`
  writes, reads and applies a mode. On a display with one mode, it says
  SKIP.
- The boot entry "Kernel panic while the desktop is shown" (GRUB, Tests)
  shows the panic over the desktop, on VMSVGA too.
- `make intel-check` runs on the build machine: `intel.c` and `lib/edid.c`
  against fake registers (`tools/intel-check`). It checks:
  - the machines the backend drives, and those it must leave alone;
  - EDID parsing, over a fake AUX channel and GMBUS;
  - the registers each mode switch writes, and in what order;
  - the cursor's GTT entries and planes.
  No virtual machine emulates Intel graphics, so this is the only test
  until a real one.
