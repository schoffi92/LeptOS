# The firewall

LeptOS's firewall lives in netd, the network server (`fw.c`). It decides
which conversations may start: a connection from outside to a program
here, or one a program here starts. It is on from the first boot: nothing
from outside gets in unless a rule lets it, programs here may reach out
anywhere, and pings are answered. Rules may be about one app, one program
or one user, and it never asks: what the rules don't decide, the defaults
do. It also drops forged packets, limits how fast one address may open
connections, and notices port scans.

## Changing it

- **Settings > Firewall** (`fwset`): on or off, the defaults, logging,
  pings, port scans, the flood limit, the rules (add, edit, remove, move;
  whose connections, with a list of the installed apps), recent blocks;
  **Apply** asks for an administrator's password (`settings.md`,
  "Firewall").
- **`fw`** in the Terminal: `fw` shows it; `sudo fw add allow in tcp port
  22`, `fw insert`, `fw delete`, `fw default`, `fw on`, `fw off`, `fw
  logging`, `fw ping`, `fw flood`, `fw scans`, `fw apply FILE`, `fw
  reload` change it (`commands.md`).
- The **tray** shows `fw N` while connections were blocked in the last 5
  minutes (N of them, from the last 32); a click opens the panel. A port
  scan is a notification.
- Or edit `/etc/firewall.conf` as root and `sudo fw reload`.

`fw` and the panel write the whole file again, with the standard comment
at the top: comments of your own in it do not survive them.

## What meets the rules

Only the first packet of a conversation meets the rules. Everything after
it passes as *tracked*, because netd follows the conversation:

| | Tracked |
|---|---|
| TCP | Every segment of a connection netd has, accepted or opened from here. A connection only exists because its first segment was allowed. One that has ended stays tracked for 2 minutes, so what the other side still sends gets a TCP reset and it (and any NAT between) lets go too; a new SYN on the same ports meets the rules. |
| UDP | Datagrams between a socket and an address and port it has talked with lately, either way: a *flow*. A flow lives 30 seconds until the other side answers, then 3 minutes after its last datagram. After a broadcast or a multicast, answers from any machine on our network to that port count, so a game finds servers on the LAN, and `lp --find` printers. |
| ICMP | An echo reply to a ping that still waits; "unreachable" and "time exceeded" about a packet of a tracked conversation (traceroute). |

Packets coming in are checked before any protocol sees them. Connections a
program starts are checked when it starts them, so it learns at once that
it was refused: `connect`, `sendto` and `ping` fail with `EPERM` (dropped)
or `ECONNREFUSED` (rejected).

These always pass:

- Everything this machine sends itself: 127.x.x.x and our own address.
- netd's own DHCP and DNS answers. The address and host names keep working
  whatever the rules say (a program's name lookup is netd's, not the
  program's).

## /etc/firewall.conf

Readable by everyone, written by root. netd reads it at start; `fw reload`
(or `NET_FW_RELOAD`) reads it again. A file that is not right changes
nothing (netd's log says which line and why); if it is broken at boot,
netd uses the defaults.

```
enabled yes          # no: everything passes
in drop              # a new connection from outside that no rule matches
out allow            # ... one a program here starts
log yes              # blocked packets in netd's log
ping yes             # echo requests no rule decides: answered
flood 50             # new TCP connections a second one address may open (0: no limit)
scans yes            # notice port scans
allow in tcp port 22
reject out to 10.0.0.0/8
drop in udp from 192.168.1.7 port 5000-5100
drop out program /bin/git
allow out tcp port 443 app netsurf
reject out user guest
```

The defaults, also what a missing file means, are the first seven lines,
with no rules.

**Actions.** `allow` lets it through. `drop` throws it away without a
word, so a scanner learns nothing. `reject` answers: a TCP reset, or an
ICMP "port unreachable" for UDP (never to a broadcast); a program here
gets `ECONNREFUSED`.

**Rules.** An action, a direction (`in`, `out`), then any of these, in
any order, each at most once:

| Word | Means |
|---|---|
| `tcp`, `udp`, `icmp`, `any` | The protocol; `any` when not given. |
| `from ADDR[/BITS]` | For `in`: who it comes from. A bare address is one machine (/32). |
| `to ADDR[/BITS]` | For `out`: where it goes. |
| `port N` or `port N-M` | `tcp`, `udp`: the service's port: ours for `in`, theirs for `out`. |
| `type NAME` or `type N` | `icmp`: `echo-request`, `echo-reply`, `unreachable`, `time-exceeded`, or a number. |
| `app NAME` | Whose: an app, a program under `/apps/NAME/` (the panel lists those installed). |
| `program PATH` | Whose: one program file, its whole path (`/bin/git`). No spaces. |
| `user NAME` | Whose: a user's programs (a name from `/etc/passwd`, or a number). |

At most one of `app`, `program`, `user`. The first rule that matches
decides; when none does, the default for that direction (`in`, `out`)
does, and for an echo request the `ping` setting. At most 64 rules. `#`
starts a comment.

## Whose connections

A rule with `app`, `program` or `user` is about the program behind the
connection:

- **Out**: the program that starts it (connects, sends the datagram,
  pings).
- **In**: the program that listens on our port: the TCP listener or the
  UDP socket. When nothing listens there, the rule matches nobody (the
  connection would be refused anyway). Pings from outside are netd's to
  answer, so an `in icmp` rule cannot name one.

A program is the file the kernel keeps for its process
(`RAT_PROC_GETPATH`): what `posix_spawn` or `exec` loaded, and for a
script the script, not its interpreter. `applaunch` names a lua-app's
script (`/apps/calc/calc.lua`), so `app calc` finds it. A lua-app run in
a Terminal window, and a Lua daemon, count as `/bin/lua`. `fork` keeps the
file, `exec` replaces it. A user name netd does not know matches nobody
(its log says so at load).

What this is not: a wall against a program that runs as you and wants
out. The C library tells the kernel which file it loaded, and a program
that loads its own code could name any file; it could also start an
allowed program to do its talking. Rules per program are for saying what
programs you trust may do, the way other desktop firewalls do.

## Protection

With the firewall on, before tracking or rules:

- **Forged sources** are dropped: from the cable, a packet cannot honestly
  come from our own address, 127.x.x.x, 0.x.x.x, a broadcast or a
  multicast group. Counted (`forged`), no line each.
- **The flood limit**: an address may start `flood` new TCP connections a
  second (default 50; `0` no limit). Its SYNs over that are dropped,
  counted (`flooded`), and one line a second says so.
- **Port scans**: an address that tries 10 different ports it may not
  reach within 10 seconds is a scan: one line (`netd: firewall: a port
  scan from ...`), at most once in 10 minutes per address, and the
  `scans_seen` counter, which the tray watches to show a notification.
  SYNs dropped by the flood limit count toward it too. `scans no` turns it
  off.
- **Pings**: `ping no` drops echo requests that no rule allows; rules
  still decide first.
- **Fragments** never get in: netd does not put fragmented packets back
  together, so it drops every fragment (`ip.c`), firewall or not.

## The log

A blocked packet is a line in netd's log (the kernel log, `logview`):

```
netd: firewall dropped tcp from 10.0.2.2:40000 to port 7999 (no rule allows it)
netd: firewall rejected udp to 10.0.2.2:9 (rule 5)
```

Only attempts are written: a TCP segment that does not start a connection
and belongs to none (not even one that ended in the last 2 minutes) is
dropped and counted, without a line; so are forged packets and SYNs over
the flood limit (`fw status` counts them). A refused connection from here
names its program:

```
netd: firewall rejected tcp to 10.0.2.2:7103 (rule 3)
```

and `fw log` shows `by fwtest (pid 41)`. When a connection from here gets
no answer at all, netd says so, and whether the firewall dropped anything
from that address meanwhile:

```
netd: no answer from 104.154.89.105:443 to our connection attempt from port 49516
```

Blocked attempts: at most 10 lines in 10 seconds, then one line counting
the rest, so a port scan cannot flood the log. `log no` keeps them out of
the log. Either way netd keeps the last 32 (`NET_FW_LOG`).

## Calls

In `<rat/net.h>`:

| Call | |
|---|---|
| `NET_FW_RELOAD` | Root only: read the file again. `RAT_EINVAL`: it is not right, nothing changed. The counters start again. |
| `NET_FW_STATUS` | `struct net_fw_status` (on or off, the defaults, ping, scans, flood, how many packets the defaults decided, how many were tracked, blocked, forged, over the flood limit, live UDP flows, port scans noticed with the last one's address and age, how long ago something was last blocked), then the rules in use with what each has decided (packets, bytes). |
| `NET_FW_LOG` | The last 32 blocked, the newest first: direction, protocol, action, the rule (0: the default), the other side's address and port, ours, how long ago, and out the program's pid and file name. |
| `NET_FW_CHECK` | Root only, for tests: what the firewall would do with a packet (in) or a conversation (out, as the caller or another process: `pid`), counting and remembering nothing. `NET_FW_CHECK_TRUST` leaves out the forged-source check (a test's loopback connection); `NET_FW_CHECK_COUNT` counts it as if it had come (the flood limit, scans, the log). The answer says why: off, local, tracked, netd's own, a rule, the default, the ping setting, or protection. |

The kernel side is one call: `procctl(RAT_PROC_GETPATH, pid, buf)` (same
user, or root) gives the program file `spawn` or `exec` named in
`struct rat_spawn` / `struct rat_exec`'s `path` (`<rat/abi.h>`).

`src/user/lib/fwconf.c` reads and writes the file (`fwconf_parse`,
`fwconf_format`, `fwconf_rule_text`); netd uses it, and so can programs
(it is in libc).

## Testing

`fwtest` (at boot, as root, after DHCP) checks the parser (settings,
rules with an app, a program, a user, 18 broken files each refused at the
right line, writing and reading back), then puts in rules of its own and asks `NET_FW_CHECK` about made-up
packets from the router: starts allowed, rejected and dropped, the rest of
a TCP connection, UDP flows, an answer to a broadcast, an ICMP error about
a flow, DHCP and DNS. Then real calls meet the rules: a datagram and a
connection refused at once, shown in the log and the counters. A broken
file changes nothing. Then rules for an app, a program and a user meet
its own listeners and connections and those of `/bin/sleep` (another
process), a refused connection names `fwtest` in the log; forged sources,
the flood limit, a port scan and `ping no` are checked. Then it runs `fw`
for each kind of change (add,
insert, delete, the defaults, logging, off and on, apply) and checks netd
has it, and that wrong ones are refused. The file it found comes back at
the end.

The rest of the boot is the check that tracking works: every test that
uses the network (DHCP, DNS, ping, NTP, HTTP, HTTPS, git) runs with the
firewall on.
