# LeptOS 2027.1 "Whisker"

*Draft. To be released on 15 January 2027.*

LeptOS is a new operating system for 64-bit PCs (x86-64), written from
scratch: its own small kernel, its own desktop, and drivers and file
systems that run as ordinary programs. It is not a Linux distribution.
Programs written for Unix can be ported to it. This is its first release.

**This release is for virtual machines.** It was tested in VirtualBox, and
only there does it promise to work. Please do not install it on a real
computer yet: that is planned for 2027.3, after tests on real hardware.

## What you need

| | |
|---|---|
| Virtual machine | VirtualBox (tested with 7.2), on a 64-bit Intel or AMD computer. Others were not tested |
| Memory | 2 GB; 4 GB for videos, games and several programs at once. It starts with 1 GB |
| Processors | 3 or more are best. LeptOS leaves the last one to VirtualBox, so with 2 it uses 1 |
| Disk | an empty one of 20 GB, on the SATA controller |
| Graphics | the controller **VMSVGA** |
| Firmware | BIOS or EFI. **Secure Boot must be off** |

## Try it

1. Make a new virtual machine (type "Other", 64-bit) as above, and put
   `leptos-2027.1.iso` in its optical drive.
2. Start it and choose **LeptOS**. After a moment you see the desktop. An
   empty disk is prepared for LeptOS by itself; a disk with something else
   on it is left alone.
3. When it asks for a password, both the name and the password are `jack`.

**To keep it:** open **Install LeptOS** on the desktop, choose the disk and
the apps you want, and press Install. Then take the ISO out and restart.
The first start asks for your language, your name and your own password.
More in [install.md](install.md).

## What is in it

- **Desktop**: windows, icons, themes, notifications, screenshots, screen
  lock, and settings for the screen, sound, network, users, disks and more.
  In English, German, French and Hungarian.
- **Office**: Documents (shows DOCX and ODT), Spreadsheet (XLSX, ODS, CSV),
  Mail (IMAP, SMTP), Calendar and Contacts (also from CalDAV and CardDAV
  servers), and printing on network printers.
- **Internet**: the browsers NetSurf and Links, and a firewall that is on
  from the first start.
- **Pictures, sound, video**: Image Viewer, Paint, Jukebox with internet
  radio, Video Player.
- **Games**: LeptOS GP, Doom, game pads, achievements. Doom comes without
  its game data: put your `doom1.wad`, `doom.wad` or Freedoom's
  `freedoom1.wad` in the folder `.local/share/doom` of your home.
- **Software Center**: installs and updates apps from signed sources.
  LeptOS's own, <https://leptos.schoffi.hu/>, is there from the start. It
  looks for updates only if you tell it to.
- **For programmers**: a terminal with the usual Unix commands, git, a C
  compiler, Lua, and the DevKit for writing and porting apps.

## What does not work

**Not there yet**

- Wi-Fi and Bluetooth. In a virtual machine the network works through the
  computer it runs on.
- A browser with JavaScript. Many modern sites, such as webmail and
  banking, do not work.
- Editing DOCX and ODT files: Documents only shows them.
- 3D graphics by the graphics card. OpenGL is version 1.1 and calculated
  by the processor.
- Sleep and hibernation.
- IPv6: only IPv4.

**Limits to know about**

- At most 16 network (TCP) connections at a time, for all programs
  together.
- After a power cut, or when the virtual machine is switched off hard, what
  was saved last may be missing. Use Shutdown in the desktop's menu.
- One program can use up all the memory; nothing stops it.
- Text copied to the clipboard can be 4 KB long at most.
- Videos up to about 1080p play smoothly; the processor does all the work.
- In VirtualBox, a virtual machine with a BIOS cannot start from an NVMe
  disk. Use a SATA disk, or turn on EFI.

**Not tried**

- Printing on a real printer, and burning a CD or DVD.

## Updates

Corrections will come as 2027.1a, 2027.1b and so on, through **System
Update** or the Software Center. Updates are signed, and LeptOS refuses
one that is not. The next larger version is 2027.2.

## Licence

LeptOS is free software under the GNU General Public License, version 2 or
later. Programs written for LeptOS may have any licence, also a closed one.
The work of others in it has its own licences: [licenses.md](licenses.md).

LeptOS comes without any warranty. Keep a copy of files that matter to you.

## Download and contact

- Download: `leptos-2027.1.iso`, from *(address on the author's site)*
- Its SHA-256: *(from the final build)*
- Source code: <https://github.com/schoffi92/LeptOS>
- Source code of GRUB, which starts LeptOS (Debian's, version
  2.12-9+deb13u4): <https://snapshot.debian.org/package/grub2/2.12-9%2Bdeb13u4/>
- Report a fault: as an issue there. Please say which version of VirtualBox you
  use and what you did; `logview` shows the system's log.
