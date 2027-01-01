# USB

LeptOS drives USB through one xHCI (USB 3) host controller, which also
serves USB 2 and USB 1.1 devices. It supports keyboards and mice, hubs,
storage (sticks, disks, card readers and CD/DVD drives), sound cards and
headsets, MIDI devices, and plugging in and out while it runs. A PC without PS/2 (most laptops, and desktops with
only USB keyboards) can be used with it.

## The pieces

- **The kernel** finds the first xHCI controller on the PCI bus (class
  0C/03/30), turns on its memory space and bus mastering, maps its
  registers (BAR0) into `xhcid` and starts it. Where the controller can
  send message-signalled interrupts (MSI, MSI-X), `xhcid` gets one. It
  looks every 5 ms (up to 20 on a busy timer) all the same.
- **`xhcid`** (`src/user/programs/xhcid/xhcid.c`) runs the controller, the
  hubs and the devices. It registers `usb` and `midi`.
- **`hid.c`** (in the same program) turns keyboard and mouse reports into
  events for the input service.
- **`inputd`** (`docs/input.md`) takes those events, and the PS/2 ones, and
  serves them to the display server: one place for every keyboard and
  mouse.
- **`stor.c`** (in the same program) talks to storage devices and keeps a
  table of their units.
- **`sound.c`** (in the same program) is the driver of USB sound cards.
- **`midi.c`** (in the same program) is the driver of MIDI keyboards, foot
  controllers and interfaces.
- **`usbstor`** (`src/user/programs/usbstor/usbstor.c`) gives each unit a
  block device, and mounts what is on it.

## The controller

`xhcid` starts by taking the controller from the BIOS (the USB Legacy
Support capability: the BIOS lets go and stops its SMIs), then resets it
and hands it its memory:

- the device context base address array (DCBAA): for each device slot,
  where the controller keeps that device's state;
- the scratchpad pages the controller may ask for;
- the command ring (Enable Slot, Address Device, Configure Endpoint...),
  rung on doorbell 0;
- the event ring, where the controller reports finished commands, finished
  transfers and port changes.

Rings are arrays of 16-byte TRBs. Each carries a cycle bit, so the reader
can tell a new entry from an old one; a link TRB at the end leads back to
the start and flips the cycle. Each device also gets a transfer ring for
endpoint 0 (control transfers), and one for each endpoint its driver uses.

The protocol capabilities say which root ports are USB 2 and which USB 3
(a USB 3 connector has one of each; VirtualBox has ports 1-8 USB 2 and 9-14
USB 3, QEMU 1-4 USB 3 and 5-8 USB 2).

## A device

When a device is on a port:

1. The port is reset. A USB 2 port is reset by `xhcid`; a USB 3 port
   enables itself. Its speed is then known.
2. **Enable Slot** gives the device a slot. **Address Device** gives it an
   address, with an input context: the slot (speed, root port, route
   string) and endpoint 0 (its ring, its packet size).
3. The first 8 bytes of the device descriptor give endpoint 0's real
   packet size (a full-speed device may use 8 to 64 bytes); **Evaluate
   Context** fixes it if it differs.
4. The device descriptor, the names (string descriptors) and the whole
   first configuration are read, then **SET_CONFIGURATION** selects it.
   The log shows the device, its interfaces and their endpoints:

        xhcid: port 1 (slot 1): 80ee:0010 'VirtualBox USB Keyboard', USB 1.1, full speed (12 Mbit/s)
        xhcid:   interface 0: class 03/01/01, HID boot keyboard
        xhcid:     endpoint 81: interrupt IN, 8 bytes, interval 10
        xhcid: port 1: keyboard ready

5. A keyboard, mouse, game pad, hub, storage device, sound card or MIDI
   device then gets its driver (below); any other device is left
   configured and unused.

## Keyboards and mice

A keyboard or mouse interface of the HID boot subclass (class 3, subclass
1, protocol 1 or 2) is switched to the **boot protocol** (SET_PROTOCOL 0),
whose reports have a fixed layout, so no report descriptor has to be
parsed. SET_IDLE 0 asks for a report only when something changes. Its
interrupt IN endpoint gets a transfer ring (Configure Endpoint) and one
transfer is always queued on it: the device answers when it has a report,
and the next transfer is queued at once.

- **Keyboard**, 8 bytes: the modifiers (a bit each for the left and right
  Ctrl, Shift, Alt and GUI keys), a reserved byte, then up to six keys
  held now, as HID usages. A report says what is held, not what changed,
  so `hid.c` compares it with the last one: keys gone are released, keys
  new are pressed. Each usage becomes its PC set-1 scancode (with E0 for
  the arrows, Insert, Home and the rest), and goes to `inputd` like a
  PS/2 key: keyboard layouts, AltGr and shortcuts work the same. A USB
  keyboard does not repeat a held key; `inputd` does, for every keyboard.
  Caps Lock lights the keyboard's LED (SET_REPORT).
- **Mouse**, 3 or more bytes: the buttons, then X and Y movement. A
  fourth byte is the wheel's: its notches go to `inputd` too (`input.md`).

## Game pads

A HID interface that is not a boot keyboard or mouse has its report
descriptor read (`lib/hidparse.c`): if it has buttons or axes, it is a
game pad or joystick. Xbox controllers are not HID; they are found by
their vendor interfaces (Xbox 360: ff/5d/01, Xbox One and Series:
ff/47/d0). Each is handed to `inputd`'s pad service as it is found, its
state fed on every change. A pad that fails just after it is plugged in
is reset on its port and set up again (twice at most). See
`gamepads.md`.

## Hubs

A hub (class 9) gets its hub descriptor read (the number of ports), and
the controller is told the slot is a hub (Configure Endpoint, with the
slot's Hub flag and port count; a USB 3 hub also gets SET_HUB_DEPTH). Its
ports are powered and then asked for their status (GET_STATUS) every
250 ms. A device on a hub port is reset by the hub (SET_FEATURE
PORT_RESET) and set up as on a root port, with:

- a **route string**: the hub port at each tier, 4 bits each, so the
  controller can find it (the log names it `port 5.1`: root port 5, hub
  port 1);
- for a low- or full-speed device behind a high-speed hub (also with
  full-speed hubs in between), the hub's
  **transaction translator** (its slot and port), which turns the
  device's slow transfers into high-speed ones.

Hubs can be five deep, as USB allows.

A device that cannot be set up is tried three times, on a root port or a
hub's; then it is left alone until it is unplugged.

## Sticks, disks and card readers

A storage device is "mass storage" (class 8). Almost every one speaks
SCSI commands over the **Bulk-Only Transport**. Each command is three
steps on the device's two bulk endpoints:

1. a 31-byte Command Block Wrapper: "USBC", a tag, the data's length and
   direction, the logical unit, the SCSI command;
2. the data, if there is any;
3. a 13-byte Command Status Wrapper: "USBS", the same tag, and passed,
   failed or phase error.

A failed command says why only when asked: REQUEST SENSE. A phase error,
or a transfer that stalls in the wrong place, is followed by reset
recovery (Bulk-Only Mass Storage Reset, then both endpoints' halts are
cleared). A read or write counts only if all of its data moved: a device
may stop short and still say "passed". A command that only asks something
gets 5 s, a read or write 30 s (60 s on a CD/DVD drive, which may be
burning); unplugging the device ends the wait at once.

A card reader has a logical unit per slot (GET MAX LUN). Each unit is a
row in `xhcid`'s table (`rat/usb.h`, at most 8). Its vendor, product,
size and sector size come from INQUIRY and READ CAPACITY (16 past 2 TiB).
A unit with sectors bigger than 512 bytes (4096, or 2048 on a CD) is
served in 512-byte blocks all the same: a write that covers part of a
sector reads the sector first.

**Block devices.** `usbstor` watches the table (`USB_WATCH` waits until
it changes). It gives each unit that comes a child of its own program,
which registers a block device and passes requests on to `xhcid`:

| Unit | Block device | Partitions |
|---|---|---|
| a stick, disk or card | `usb0`..`usb7` (the lowest number free) | `usb0p1`, `usb0p2`... (`diskpart`, MBR or GPT) |
| a CD/DVD drive | `cd4`..`cd7` (`cd0`..`cd3` are SATA drives) | none: a disc is one filesystem (`cdrom.md`) |

Then `disks automount usbN` mounts every volume on it at `/mnt/<label>`
(or `/mnt/<uuid>`, `/mnt/<device>`). That covers ext2, FAT and exFAT
(`fat.md`), and RatFS. A FAT volume's files are the user's at the screen.
The desktop offers to open the stick in Files.

**Eject.** `disks eject usb0`, Files' **Eject**, or the Disks window's
**Eject**:

- every volume on the stick is unmounted (refused while a file there is
  open);
- the device is asked to write out its cache and stop (SYNCHRONIZE
  CACHE, START STOP UNIT). If it cannot write the cache, it is not
  ejected, and `disks` says so;
- the block device and its partitions end.

The unit stays ejected until it is pulled out. The user at the screen may
eject without a password: `usbstor` registers the service `usbstor`,
which runs `disks eject` as root for them.

**Pulled out without ejecting**: the unit goes from the table, its block
device and partitions end, and each filesystem server, which watches its
device, takes its mount away. FAT and ext2 write every request out before
answering it, so what was saved is on the stick. A disk may still have the
last of it in a cache of its own: `xhcid` tells it to write that out one
second after the last write, and `powerd` before the computer goes off
(`USB_SYNC`).

**Another card in the reader**: the reader says so once, to whatever
command comes next. The unit then gets a new id: requests meant for the
old card fail, its volumes are unmounted, and the new card is served and
mounted like one just plugged in. Nothing is written to the wrong card.

## Plugging in and out

A root port reports a change with a Port Status Change event; a hub port
in its status. A device that was unplugged is removed with everything
behind it: a keyboard's held keys are let go first (so `inputd` does not
keep them pressed), then **Disable Slot** gives its slot back. A device
that was plugged in is set up.

Port events can arrive in the middle of something else (a control
transfer waiting for its event), so they are only noted there and handled
from the main loop. The kernel has no way to give DMA memory back, so each
device entry keeps its pages for the next device that uses it.

## Testing

- **VirtualBox** (no Extension Pack needed): `--usbxhci on --keyboard usb
  --mouse usb`, and also `--usbohci off --usbehci off`. Without those, a
  USB keyboard or mouse turns on VirtualBox's USB 1.1 controller (OHCI)
  and sits there, where LeptOS does not look.
- **QEMU**, for hubs and plugging: `-device qemu-xhci,id=xhci -device
  usb-hub,bus=xhci.0,port=1 -device usb-kbd,bus=xhci.0,port=1.1`, and
  `device_del`/`device_add` in the monitor. QEMU's hub is full speed, so
  the transaction translator path and USB 3 hubs have not been tried.
- **Storage**, in QEMU: `usb-storage` sticks (one with an MBR and ext2,
  one with 4096-byte sectors through `usb-bot` and `scsi-hd`) and a CD
  drive (`usb-bot` and `scsi-cd` with the boot ISO). `usbtest` checks the
  units and their block devices:
  - reads, writes and their bounds;
  - partitions mounted by themselves;
  - FAT on a whole stick;
  - eject, and the CD drive (`cdrom.md`).

  Then the monitor pulls a stick out, plugs it in again, and swaps the
  disc. Another card is tried with `usb-storage,removable=on` and the
  monitor's `change`, a disk that cannot write its cache out with
  `blkdebug` (an error on every flush), a slow one with
  `block_set_io_throttle`.

- **Sound**, in QEMU: `-device nec-usb-xhci,id=x -audiodev
  wav,id=a,path=out.wav,out.frequency=48000 -device
  usb-audio,bus=x.0,audiodev=a`, and `device_del`/`device_add` while
  something plays. That card is a simple one: class 1, playback only, no
  clock of its own. The rest was tried with a pretend device on QEMU's
  `usb-redir` (class 2 at high speed and class 1 at full speed, each with
  a feedback endpoint and a microphone). No real card has been tried yet.
- **MIDI**: QEMU has no such device, so `tools/usbmidi-test/pretend.py` is
  one, on `usb-redir`; how to start it is at its top. What is typed there
  comes from the "keyboard". Tried with it: messages both ways, 900 notes at
  once with none lost, two programs reading the same device, transfers that
  fail, pulling it out and putting it in again, one to three plugs, bulk and
  interrupt endpoints, full and high speed. No real device has been tried yet.

## Sound cards

`sound.c` knows USB Audio Class 1.0 (nearly every headset and simple card)
and 2.0 (better DACs, at high speed). One is used at a time, the first
that can play. While it is plugged in, it takes over from the built-in
card; when it is unplugged, the built-in one goes on (`docs/sound.md`).

- **The format** is the setting that suits best: 48000 Hz if the card has
  it, else 44100, else what there is; two channels before one or more;
  16 bits before 24 and 32. The microphone runs at the same rate, and if
  no rate suits both, there is no microphone.
- **Volume**: the card's own mute is lifted and its volume set to 0 dB.
  How loud it is, is audiod's to say. The microphone's volume stays as the
  card has it.
- **Isochronous transfers** go out at every interval (1 ms, or 125 us at
  high speed) and are never repeated, so some must always be queued:
  24 ms of them, filled up as each group of 4 ms is played. Without
  interrupts it is 60 ms.
- **The clock**: a rate that does not divide into packets, 44100 Hz for
  one, makes some of them a sample longer. A card with a clock of its own
  says on its feedback endpoint how many samples it really wants, and gets
  that many.
- While it waits for something else, a disk or a port's reset, `xhcid`
  goes on handling events, so the sound does not stop. While there is a
  sound card, it is an urgent thread (`docs/smp.md`), as sound drivers are.

The log says what was found, or why a card cannot be used
(`logcat | grep usbsnd`).

## MIDI

`midi.c` drives what follows the USB MIDI 1.0 class, which is nearly every
keyboard, pad, foot controller and interface that needs no driver of its
maker's; four at a time. A sound card with MIDI sockets is both.

Programs ask the service `midi` (`src/include/rat/midi.h`):

- `MIDI_LIST`: the devices, with a name, the port, and how many plugs
  ("cables") each has in and out;
- `MIDI_READ`: the events from a number on, each with the time it came. If
  there is none yet, the answer waits for one, a second at most;
- `MIDI_WRITE`: events for a device. One that does not take them says how
  many it took.

Any number of programs can read one device, and each gets everything: the
driver keeps the last 1024 events, and a reader that comes too late is told
how many it missed. A device that is put in again has a new number. Every user
may ask, as with keyboards at the screen: MIDI devices have no owner.

There is no library for it. SACL's `src/midi.c` (LGPL) is one, for C, and
Jackdaw uses it too.

## Limits

- MIDI: USB MIDI 1.0 only, not 2.0's new packets; no names for a device's plugs;
  no links between programs, only to devices.

- Sound cards: PCM of 16, 24 or 32 bits, two channels heard; not USB Audio
  Class 3, not SuperSpeed, and none that only records (a webcam's
  microphone). No choice of the card, the rate or the bits.

- The first xHCI controller only; older controllers (UHCI, OHCI, EHCI)
  are not driven. Most PCs since about 2012 route every port through xHCI.
- Keyboards and mice in the boot protocol only: no report descriptors, so
  no extra keys (media, power). A mouse's wheel is read from the fourth
  byte of its boot report, which most mice send.
- Storage over Bulk-Only Transport only: not UAS (USB Attached SCSI,
  which fast USB 3 disks prefer; they fall back to Bulk-Only) and not the
  old CBI floppy drives.
- No other device classes: no network. Game pads and joysticks
  are read (HID, and the Xbox controllers' own protocols): see
  `gamepads.md`.
- At most 16 devices at a time.
- Interrupts only shorten the wait: everything is read when `xhcid` looks,
  and on a controller without MSI that is every 5 to 20 ms.
