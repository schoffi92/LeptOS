# Planned for later versions

| Version | |
|---|---|
| 2027.1a to 2027.2 | real hardware, by a system patch ([release-2027.1.md](release-2027.1.md)) |
| 2027.1a | the SATA driver's flush |
| 2027.1a or 2027.1b | TRIM; RatFS writes less often |
| 2027.1b | Wi-Fi and Bluetooth through USB adapters |
| 2027.2 | POSIX.1-1996 |
| 2027.4 | POSIX.1-2001 |
| 2027.8 | POSIX.1-2008; a swap partition for hibernation and fast boot |

## 2027.1a and 2027.1b: disks and SSDs

- [ ] **SATA flush** (2027.1a). No flush was found in `ahcid`: check, and
      have the disk write out its own cache when data must be safe, or a
      power cut loses what LeptOS took for saved. `nvmed` flushes after
      every write.
- [ ] **TRIM**: tell an SSD which blocks are free (SATA, NVMe), by a command
      run now and then rather than at every delete.
- [ ] **RatFS writes less often**: changed blocks stay in the cache and go
      out together after some seconds, at once for `fsync` and a shutdown.
      Today 100 bytes added to a file write two blocks of 4 KB. First the
      journal must cover all metadata, not only renames and cut files, or a
      power cut could damage the volume.

Which physical block is written is the SSD's own work (wear levelling), not
the file system's.

## 2027.1b: USB Wi-Fi and Bluetooth

- [ ] **USB Wi-Fi adapters**, with WPA2/WPA3 and a list of networks in the
      Network panel.
- [ ] **USB Bluetooth adapters**: keyboards, mice and gamepads, then
      headphones.

Both can be tried in a virtual machine, with the adapter passed through to
it. Cards built into a computer (PCI Express) are not part of this.

To settle before starting:

- Which adapters: the chips to support first, and one of each to test with.
- Firmware: many of these chips need a file from their maker. Whether its
  licence lets LeptOS ship it decides which chips are possible.

## 2027.8: hibernation and fast boot

- [ ] **A swap partition**, only to keep the memory's contents while the
      computer is off. LeptOS does not move memory to disk while it runs
      (virtual memory in that sense): not in any 2027 version.
- [ ] **Hibernation**: everything that is open is there again after the next
      start.
- [ ] **Fast boot**: a setting that can be turned on and off.

To settle before starting:

- What fast boot saves. Proposed: the system after everybody has logged out,
  so a shutdown keeps no user's programs.
- Whether it is on or off at first.
- The partition: how large, made by the installer, and what an installed
  system without one does.
- Every driver must set its device up again after the start; today they do
  it once.
- The saved memory holds passwords and keys: only root may read the
  partition, and it should be encrypted or wiped after use.
- When not to use what was saved: another kernel or a system patch since
  then, other hardware, or a disk changed meanwhile by another system.
