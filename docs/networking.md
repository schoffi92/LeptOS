# Networking in LeptOS

LeptOS has its own TCP/IP stack. It runs as one user-space server, `netd`,
on top of a network card driver: `e1000d` for Intel's PRO/1000 family,
`rtl8168d` for Realtek's RTL8111/8168 (see [Network cards](#network-cards)).
Programs reach it
in one of two ways: native programs call netd directly (`<rat/net.h>`), and
POSIX programs use ordinary BSD sockets, which the POSIX layer turns into
those same calls. Without a network card `netd` still runs: programs on the
computer reach each other at 127.0.0.1, and what wants out hears that the
network is down.

```
 wget  curl  socktest          ping  ifconfig  nettest
   |     |      |                 |      |        |
 BSD sockets (posix/socket.c)     |      |        |
   |     |      |                 |      |        |
   +-----+------+--- <rat/net.h> -+------+--------+
                         |
                       netd      ARP, IPv4, ICMP, UDP, DHCP, DNS, TCP
                         |
                     <rat/nic.h>
                         |
              e1000d or rtl8168d the card: rings of frames, an interrupt
```

## The pieces

| Part | Where | What it does |
|---|---|---|
| e1000d, rtl8168d | `src/user/programs/e1000d`, `rtl8168d` | The drivers; the kernel starts one. It registers `eth0` (root only): send a frame, fetch the frames that came in (it sends `NIC_MSG_RX` first, so the client knows to fetch). |
| netd | `src/user/programs/netd` | The stack, in one process with one loop, so it needs no locks. One file per protocol: `arp.c`, `ip.c` (with ICMP and loopback), `udp.c`, `dhcp.c`, `dns.c`, `tcp.c`; and the firewall, `fw.c` (`docs/firewall.md`). |
| `<rat/net.h>` | `src/include/rat/net.h` | netd's calls: `NET_INFO`, `NET_PING`, `NET_RESOLVE`, `NET_TCP_*`, `NET_UDP_*`, `NET_POLL`, `NET_FW_*`. |
| BSD sockets | `src/user/posix/socket.c` | `socket`, `connect`, `bind`, `listen`, `accept`, `send`, `recv`, `poll`, `select`, `getaddrinfo` and the rest; the headers are in `src/user/posix/include`. |
| httpc | `src/user/lib/httpc.c` | A small HTTP/1.1 client: http and https, redirects, chunked encoding. Shared by wget and curl. |
| tls | `src/user/lib/tls.c` | TLS 1.2/1.3 on a connected socket, over Mbed TLS 4 (`third_party/mbedtls`). Checks the server's certificate against `/etc/ssl/certs/ca-certificates.crt` (Mozilla's list). httpc, tls and Mbed TLS are archives (`libnet.a`, `libmbedtls.a`): only programs that use them carry them. |
| ossl | `src/user/lib/ossl/` | The OpenSSL API, the part a TLS client needs, over Mbed TLS: for programs written for OpenSSL (Links). Headers in `lib/ossl/include/openssl/`; an archive, `libossl.a`. |
| libcurl | `third_party/curl` | curl's library (8.24.0), for NetSurf: http and https over Mbed TLS (curl's own backend), easy and multi interfaces. Configured by `src/user/lib/curl/curl_config.h`; an archive, `libcurl.a`, linked only into the programs that ask for it. (`/bin/curl` is our own tool, not this.) |
| NetSurf's libraries | `third_party/netsurf` | From NetSurf 3.11, for the browser: the HTML parser (hubbub), the DOM (libdom), CSS (libcss), the public suffix list, Unicode, GIF and BMP decoders. One archive each, linked only into programs that ask for them (`NS_PROGRAM` in `src/user/mk/netsurf-libs.mk`). No network code of their own: NetSurf fetches through libcurl. |

## How a call becomes packets

`curl http://example.com/`:

1. `getaddrinfo` sends `NET_RESOLVE`. netd asks the DNS server that DHCP
   named, over UDP port 53, and replies when the answer comes.
2. `connect` sends `NET_TCP_CONNECT`. netd sends a SYN to the router's MAC
   address, because example.com is not on our network: ARP finds the router
   first. netd replies once the SYN-ACK has come back and it has sent the
   final ACK.
3. `send` sends `NET_TCP_SEND`. netd keeps the data until it is
   acknowledged, and sends it again if it is not.
4. `recv` sends `NET_TCP_RECV`. netd replies as soon as data is there.
5. `close` sends `NET_TCP_CLOSE`. netd sends a FIN after any data still
   queued.

A call that has to wait (a ping, a lookup, a connect, a receive, a poll) is
answered later: netd goes on serving other programs meanwhile. Every
socket belongs to the process that opened it, and netd closes whatever a
process leaves open when it ends.

## Addresses

DHCP lends netd its address, netmask, router and DNS server a second or so
after boot. Under VirtualBox's NAT that is usually 10.0.2.15/24 with
router 10.0.2.2. 127.0.0.1, and our own address, are loopback: those
packets never reach the card.

`/etc/network` can give a fixed address instead, or a DNS server of our
own (`lib/netconf.h`):

```
mode=static
address=192.168.1.20/24
router=192.168.1.1
dns=192.168.1.1
```

`mode=dhcp` (the file as shipped) asks DHCP, and a `dns=` line there is
used instead of the DNS server DHCP names. netd reads the file at start.
Root changes it with `netcfg`, or the Network panel in Settings, and netd
takes the new settings at once (`NET_RELOAD`, root only). A wrong file
changes nothing; netd's log says which line is wrong. Leaving DHCP, netd
gives the lease back (DHCPRELEASE).

```
$ netcfg
eth0     link up, 08:00:27:19:fe:fa
mode     dhcp (the address lent by the network)
address  10.0.2.15/24
router   10.0.2.2
dns      10.0.2.3
lease    86400 s (24h 00m)
$ sudo netcfg static 10.0.2.15/24 10.0.2.2 dns 10.0.2.3
$ sudo netcfg dhcp               (waits, at most 15 s, for the address)
$ sudo netcfg reload             (after editing the file by hand)
```

Connections open at the time of a change break when the address changes.

### The computer's name

`/etc/hostname` holds it, on one line: `leptos` as shipped. It is 1 to 63
letters, digits and hyphens, with no hyphen at either end (`lib/hostname.h`);
with no file, or another text in it, the computer is `leptos`.

```
$ hostname
leptos
$ sudo hostname burrow
```

The Network panel in Settings has a field for it, and so has the installer
(`leptinstall install ... --name NAME`). Programs get it from `uname` (its
`nodename`) and `gethostname`, the shell's prompt from `\h`, and a login
has it in `$HOSTNAME`.

netd gives the name to the DHCP server with every request (option 12), so
a router can list the computer by it, and many routers let the others on
the network find it by that name. After a change `hostname` asks netd to
tell the server at once (`NET_HOSTNAME`, root only): it renews the lease,
and the address and open connections stay. With a fixed address nobody is
told. LeptOS itself looks names up only at the DNS server: whether another
computer's name is found is up to the router.

Programs read the address with `getifaddrs` (`<ifaddrs.h>`): `lo`
(127.0.0.1/8) and `eth0` with its address, netmask and broadcast address
once DHCP has given one. `if_nametoindex` numbers them 1 and 2.

A UDP datagram sent to 255.255.255.255 or to the subnet's broadcast
address (10.0.2.255 above) goes out to every host on the link, and to this
one too, as on Linux: a game looking for servers on the LAN finds one
running on the same machine. `SO_BROADCAST` is accepted; sending to a
broadcast address works with or without it.

## Tools

| Command | |
|---|---|
| `ifconfig` | The interface: MAC address, link, address, router, DNS server, lease. |
| `netcfg [dhcp [dns A] \| static A/SIZE ROUTER [dns A] \| reload]` | Show how the address is got (DHCP or fixed), or change it (root): see Addresses. |
| `ping [-c N] [-s size] host` | ICMP echo, with round-trip times. Takes names or numbers. |
| `wget [-q] [-S] [-O file] [-P dir] [-T s] [--no-check-certificate] URL...` | Download to files. Redirects are followed; existing files are never overwritten (`name.1`, ...); progress bar on a terminal. |
| `curl [-LiIfsSvk] [-o file \| -O] [-X m] [-H h] [-d data\|@file] [-w fmt] URL` | Transfer one URL to standard output or a file; POST, extra headers, `-w '%{http_code}\n'`. Exit codes as curl's. |
| `links [URL]`, `links -dump URL` | The Links web browser, in the terminal; `-dump` writes the page as text. See `links.md`. |

### HTTPS

`https://` URLs go through TLS. The server's certificate must be signed
(through a chain) by one of the root authorities in
`/etc/ssl/certs/ca-certificates.crt`, be valid today and be for the name in
the URL. Otherwise the transfer stops before anything is sent: curl exits
with 60 (35 if the handshake itself failed), wget with 5, and the message
says why ("The certificate validity has expired", "... does not match with
the expected CN", "... not correctly signed by the trusted CA").

`curl -k` and `wget --no-check-certificate` skip the check. The connection
is still encrypted, but to whoever answered: anyone in between could read
and change it. `curl -v` shows the TLS version, the cipher and whom the
certificate names.

Certificates have dates, so the clock matters: POSIX programs read the
wall clock from the RTC (taken as UTC; in VirtualBox set "Hardware clock
in UTC"). A clock far off makes every certificate look expired or not yet
valid: set it with `sudo date -s` (`settings.md`, "Date and Time"). The random numbers TLS needs come from the kernel (`getentropy`).

To update the authorities, replace `third_party/cacert/cacert.pem` with a
new https://curl.se/ca/cacert.pem (see `third_party/README.md`).

### Programs written for OpenSSL

Most ported programs speak TLS through OpenSSL's API (`SSL_connect`,
`SSL_read`, `X509_check_host` ...). `lib/ossl` offers that API over Mbed
TLS, so such a program builds unchanged with `#include <openssl/ssl.h>`.
It is the client half only: TLS 1.2 and 1.3 on a socket, the trusted
authorities (the system's file, a PEM file, or certificates added one by
one), the server's certificate and chain, the host-name and IP checks,
PEM from memory, and the error queue. No server side, client
certificates, session reuse or EVP; `openssl/ssl.h` lists what there is.

It behaves as OpenSSL does where programs depend on it:

- **Non-blocking sockets.** `SSL_connect`, `SSL_read` and `SSL_write`
  return -1 and `SSL_get_error` says `SSL_ERROR_WANT_READ` or
  `_WANT_WRITE`; the program waits with poll/select and calls again.
- **A bad certificate does not stop the handshake.** It finishes,
  `SSL_get_verify_result` says what is wrong ("expired", "unable to get
  local issuer"), and the program decides: Links warns and asks. The host
  name is a separate check, `X509_check_host`, as in OpenSSL. (A program
  that sets `SSL_VERIFY_PEER` gets the strict behaviour of curl and wget.)

Underneath, each `SSL` is a complete Mbed TLS connection with its own
settings, fixed at the first `SSL_connect`.

### When a server or page cannot be reached

Each tool answers one question. Go down the list until one fails: the
first failure is where the trouble is.

| Step | Command | If it fails |
|---|---|---|
| 1. Do we have an address? | `ifconfig` | No `inet` line: DHCP got no answer. Check the card and the cable (VirtualBox: the network adapter). |
| 2. Can we reach the router? | `ping 10.0.2.2` (the `router` from ifconfig); `arp` | `arp` shows the router "asking": nothing answers on our own network. |
| 3. Do names work? | `nslookup example.com` | `NXDOMAIN`: the name does not exist (a typo?). A timeout: the DNS server does not answer; try another one: `nslookup example.com 8.8.8.8`. |
| 4. Can we reach the host? | `ping host`, `traceroute host` | traceroute shows the last router that answered: the packets get lost after it. (Many hosts ignore pings: a silent ping alone proves little.) |
| 5. Is the service there? | `nc -z -v host 80`, `telnet host 80` | "refused": the host is up, but nothing listens on that port. No answer at all: a firewall drops it. |
| 6. Does it answer properly? | `curl -v URL`, `curl -I URL` | The status line and headers show what the server says (404, a redirect ...). |
| 7. (https) Is the certificate trusted? | `curl -v https://...` | Exit 60 and the reason. "expired" or "not yet valid" for every site: check the clock (`date`). |

| Command | |
|---|---|
| `nslookup [-type=A\|AAAA\|CNAME\|MX\|NS\|TXT\|SOA\|PTR\|ANY] name [server]` | Asks a DNS server directly (its own UDP query, not netd's resolver) and prints every record: aliases, all addresses, mail servers. An IPv4 address is looked up backwards (PTR). |
| `traceroute [-m hops] [-q probes] [-w s] host` | The routers on the way: echo requests with TTL 1, 2, 3 ... each answered by the router where it runs out ("time exceeded"). Under VirtualBox's NAT only the first hop (10.0.2.2) answers. |
| `telnet host [port]` | Type to a TCP server by hand, a line at a time (sent with CR LF). Ctrl-] quits. To port 23 it refuses the server's Telnet options. |
| `nc host port`, `nc -l port`, `nc -u ...`, `nc -z host p1-p2` | netcat: raw TCP or UDP, connect or listen; `-z` checks which ports are open. |
| `netstat`, `netstat -s` | Every connection and socket with its state, queues and owner; `-s`: netd's counters (packets, drops, resends, resets). |
| `arp` | netd's ARP cache: which MAC belongs to which address on our network. |

`telnet` and `nc` read the keyboard through `lib/termline.c`: raw mode with
VMIN = 0, so the program can watch the socket and the keys at once, and
redraw the half-typed line when data arrives. Without a terminal (a file,
the boot console) they read standard input as it is, and its end is sent
as a TCP half-close (`shutdown`).

## Network cards

The kernel looks at every Ethernet card on the PCI bus and starts the
driver of the first one in `src/include/rat/nic_ids.h`, the list of cards
with a driver; for the others it logs `Ethernet card 10ec:8139: no driver
for it`. It maps the card's registers into the driver, sets up its
interrupt (MSI-X, MSI or its line; `docs/interrupts.md`) and starts it with
`main(registers, RAT_NIC_ARG(IRQ, device ID))`. The driver looks its card
up in the same list. One card is used: the network is `eth0`.

| Driver | Cards | Tried on |
|---|---|---|
| `e1000d`, 8254x | 82540EM, 82543GC, 82545EM (PCI) | VirtualBox (all three), QEMU `e1000` |
| `e1000d`, 82574 | 82574L, 82574LA, 82583V (PCIe) | QEMU `e1000e`, with MSI-X |
| `e1000d`, PCH | I217, I218, I219 (LM and V, every generation Linux knows): the Ethernet in Intel's chipsets, in most Intel desktops and laptops since 2013 | not yet: written from Intel's documentation |
| `rtl8168d` | RTL8111/8168 (`10ec:8168`, `10ec:8161`), RTL8101/8102 (`10ec:8136`) | not yet: no emulator has one |

**e1000d** treats the three Intel families alike once they run: the same
registers for the MAC, the rings and the interrupt causes, and the same
"legacy" descriptors. They differ in starting:

- the 8254x and 82574 read the MAC from their EEPROM (the 82574's `EERD`
  register has its bits elsewhere);
- the 82574 under MSI-X routes every cause to vector 0 through `IVAR`, and
  reports a received frame as `RXQ0` rather than `RXT0`;
- a PCH part shares the chip with Intel's Management Engine. Before a
  reset, e1000d takes the software flag (`EXTCNF_CTRL`) so the ME keeps
  off; it wakes the PHY from Ultra Low Power (asking the ME through
  `H2ME`, or power-cycling the PHY through `LANPHYPC` if it still does not
  answer); after the reset it waits for `LAN_INIT_DONE` and sets
  `DRV_LOAD`. The MAC comes from the firmware (the BIOS's flash). Linux's
  chip-specific workarounds (K1, the PHY's per-revision settings) are not
  done.

**rtl8168d** resets the chip, reads the MAC from `IDR0-5`, and runs
Realtek's descriptor rings, where an OWN bit in each descriptor says whose
it is (no head and tail registers) and EOR marks the ring's end. It leaves
the PHY as the BIOS set it, so the link negotiates by itself; the
per-version PHY settings and firmware patches Linux loads are not done.
The log names the chip's version (`chip version ...`: Realtek's XID
in `TxConfig`), which is what to look up if one misbehaves.

Both drivers poll their card every 10 ms until the first interrupt
arrives, so a card whose interrupt never comes still works.

### Adding a driver for another card

1. Add its PCI IDs to `RAT_NIC_IDS` in `src/include/rat/nic_ids.h`, with a
   family; give the family its driver's name in `rat_nic_driver`.
2. Write the driver in `src/user/programs/<name>/` (every directory there
   is built) and add it to the boot modules in `src/boot/grub.cfg`. Start
   from `rtl8168d.c`, the shorter one: `main(arg0, arg1)` gets the
   registers' address and `RAT_NIC_ARG`; DMA memory comes from
   `sys_dma_alloc` (its physical address is what the card is given).
3. Serve `<rat/nic.h>` as `eth0`: `NIC_INFO` (MAC, link, speed),
   `NIC_SUBSCRIBE`, `NIC_SEND` (one frame, no CRC), `NIC_RECV` (one frame
   or none), and one `NIC_MSG_RX` notice when frames arrive until the
   client has drained them. Interrupts come as `RAT_MSG_IRQ`; answer each
   with `sys_irq_ack`. Only root may use `eth0`.
4. Nothing above it changes: netd and every program work as they are.

## Limits, on purpose

- IPv4 only. No IP fragments: packets that arrive in fragments are dropped.
- TCP drops segments that arrive out of order, and the sender sends them
  again. That is correct, only slower on a lossy line. There is no window
  scaling, so a window is at most 64 KiB.
- At most 16 TCP connections and 16 UDP sockets at a time; 32 datagrams
  wait per UDP socket (more are dropped). A finished connection keeps its
  place for 30 seconds (TIME_WAIT), unless a new one needs it.
- Multicast is only sent (TTL 1, and 255 to 224.0.0.x): a program can ask a
  group and gets the answers sent to its own port, which is how printers
  are found (`printing.md`). Joining a group is not possible.
- Sockets are not passed to programs this one starts.
- `connect` always waits for the handshake, even on a non-blocking socket.
- The firewall lets in nothing new from outside unless a rule allows it
  (`docs/firewall.md`): a server here needs an `allow in` rule.

## Testing

`fwtest` checks the firewall (`docs/firewall.md`). The boot tests are `nettest` (raw ARP through the driver), `nettest ping`
(DHCP, DNS, ping; run again after `netcfg static` and after `netcfg dhcp`,
so a fixed address and the way back are tried), `nettest tcp` (HTTP to example.com) and `socktest` (BSD
sockets over loopback; HTTPS to example.com, and an expired certificate at
expired.badssl.com that must be refused) and `ossltest` (the OpenSSL API:
certificates from memory, names and host checks offline; then example.com
over a non-blocking socket, an expired certificate that is reported but
not refused, and a host name that does not match). Without a network card
the network parts say SKIP. `libcurltest` checks libcurl: the URL API,
escaping and dates offline; then the easy interface over http and https, two
transfers at once on the multi interface, and the two certificate refusals.
`nslibtest` needs no network: it parses HTML into a DOM (implied end tags,
a repaired table, a `<meta charset>`), selects CSS styles for its elements,
and decodes a GIF and a BMP.

For a VM:

- **The card:** `--nic1 nat --nictype1 82540EM` in VirtualBox; in QEMU
  `-device e1000` or `-device e1000e` (the 82574L, with MSI-X).
- **Reaching a server on the host:** the guest's 10.0.2.2 is the host's
  localhost only with `--nat-localhostreachable1 on`.
- **A lossy line:** `netd --drop N` throws away every Nth TCP segment.
