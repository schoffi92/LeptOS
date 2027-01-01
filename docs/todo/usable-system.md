# What LeptOS lacks as an everyday system

As of 1 January 2027. Collected from the documents and a keyword search of
the source, not by testing each part: check an item before starting on it.

LeptOS is usable in a virtual machine. It has a desktop, an installer, a
firewall, mail, a calendar, a spreadsheet, a video player, printing, sound,
USB, games and a C compiler. For everyday use it lacks three main things:
proof that it runs on a real PC, Wi-Fi, and a modern web browser.

A realistic first goal: usable on one chosen desktop PC with a network
cable, not on any laptop.

## Needed before daily use

- [ ] **A real PC.** LeptOS has not met one yet. The Realtek driver
      (`rtl8168d`), the Intel chipset network cards (I217 to I219) and the
      Intel graphics driver have never run on real hardware. The checklist
      is in [install.md](../install.md), "Trying a real PC".
- [ ] **A Wi-Fi driver**, with WPA2/WPA3 and a list of networks in the
      Network panel. There is none, so most laptops are offline. A driver for USB
      network adapters or a phone's tethering is a much smaller first step.
      USB Wi-Fi adapters are planned for 2027.1b
      ([later-versions.md](later-versions.md)).
- [ ] **A browser with JavaScript.** NetSurf has no JavaScript, tabs or
      downloads ([netsurf.md](../netsurf.md)). The DevKit has a port of V8,
      but a browser such as Chromium or Firefox also needs most of the calls
      in the next section.
- [ ] **Laptops:** sleep, battery status, touchpads on I2C. None of these was
      found in the source. Planned for 2027.2d to 2027.2v
      ([later-versions.md](later-versions.md)).

## Needed to run more software

[posix.md](../posix.md), "What is missing", has the whole list.

- [ ] **Between processes:** shared memory (`shm_open`), semaphores
      (`sem_open`, `PTHREAD_PROCESS_SHARED`), local sockets (`AF_UNIX`).
      Without semaphores, Python's `multiprocessing` has no `Pool`, `Lock` or
      `Queue`.
- [ ] **A file deleted while it is open** is gone at once, on RatFS and ext2.
      POSIX keeps it until the last descriptor closes; temporary files rely
      on that. (Python's port has a workaround.)
- [ ] **Files:** `openat` and the other `*at` calls, `flock`, `mmap` with
      `MAP_SHARED` and `PROT_WRITE`.
- [ ] **Events:** `epoll`, or something like it.
- [ ] **Network:** IPv6.

## Needed for trust and comfort

- [ ] **Updates over the internet.** The Software Center installs and
      updates apps, and brings system updates, from signed sources. LeptOS's
      own, <https://leptos.schoffi.hu/>, is built in; the site is not up yet.
- [ ] **Disk encryption.** Planned for 2027.2m.
- [ ] **Secure Boot:** LeptOS is unsigned. Planned for 2027.2u.
- [ ] **Editing text documents:** DOCX and ODT can be viewed, not edited
      ([office.md](../office.md)).
- [ ] **A Bluetooth driver**: USB adapters first, then keyboards, mice,
      gamepads and headphones. Planned for 2027.2c.
- [ ] **Accelerated 3D graphics:** OpenGL is drawn by the processor.
- [ ] **A screen reader.**

## Suggested order

1. Start LeptOS on one real PC, best a desktop with a wired Intel or Realtek
   network card, and collect a report with `hwreport`. What it shows may
   change all the other priorities.
2. Fill the gaps in files and between processes. They are well defined, can
   be tested in virtual machines, and make most later ports easier.
3. LeptOS's own update source, so that testers get fixes without a new disc.
4. The browser and Wi-Fi, the two largest jobs.
