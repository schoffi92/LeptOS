# Links, the web browser

`links` is the [Links](http://links.twibright.com/) browser, version 2.30,
in text mode: pages are laid out in the terminal, with tables, frames and
forms, and followed with the keyboard. It speaks http and https (and
reads local files), and keeps its settings, bookmarks and history in
`~/.links2/`.

It is an application pack, `links.lapp`, installed at `/apps/links` (and
removable with `pkg remove links`, like any pack). From the desktop, the
**Links** icon (`applaunch links`) opens a Terminal window running Links
on the pack's start page, a short page of keys and places to try: the
manifest says `"terminal": true`, so applaunch runs
`/bin/terminal -T Links /apps/links/bin/links <start page>`. The start
page is the manifest's `default_args`, so `applaunch links <url>` opens
that URL in place of it. In a shell,
`links` is found by name like any pack's program, and runs in that
terminal.

```
links                          # an empty page; g opens a URL
links https://example.com/     # that page
links /usr/share/doc/page.html # a local file
links -dump URL > page.txt     # the page laid out as text, to stdout, then exit
links -source URL > page.html  # the page as it came, to stdout
```

## Keys

| Key | What |
|---|---|
| Up, Down | the previous / next link |
| Right, Enter | follow the link |
| Left, `z` | back |
| PgUp, PgDn, Home, End | scroll |
| `g` | go to a URL |
| `/`, `?`, `n`, `N` | search forward, back, next, previous |
| `s` | bookmarks |
| `\` | the page's source |
| `=`, `\|` | about the page; its HTTP headers (TLS version and cipher too) |
| Ctrl-R | load again |
| Esc | the menu (settings are under Setup) |
| `q` | quit (it asks) |

The full list is `third_party/links/KEYS`.

## Language

Links has its own translations built in, Hungarian, German and French
among them, and speaks the user's language (Appearance) by itself: it
follows `LANG`, which applaunch sets for every app it starts. It writes
UTF-8 when `LANG` ends in `.UTF-8` (`ENABLE_UTF8` in
`src/user/lib/links/config.h`), so accented letters show as they are.
Setup → Language picks another one for Links alone. Frames and tables
stay drawn with `+`, `-` and `|`: the Terminal font has no box-drawing
characters.

## Certificates

An https page whose certificate cannot be trusted (expired, not signed by
an authority in `/etc/ssl/certs/ca-certificates.crt`, or for another
name) is not shown at once: Links says what is wrong and asks whether to
go on. In `-dump` and `-source` mode there is no one to ask, so it
refuses ("Invalid certificate") and exits with 1. Setup → Network options
→ SSL options sets this: accept, warn (the default) or refuse.

TLS is Mbed TLS, through `src/user/lib/ossl` (the OpenSSL API Links is
written for); see "Programs written for OpenSSL" in `networking.md`.

## Limits

What LeptOS does not have yet, and what that changes:

- **Looking up a name waits.** Links normally looks names up in a forked
  child so that the screen stays alive; it is built without fork (it came
  to LeptOS before `fork` did), so the whole browser waits for the answer
  (usually a moment, up to the DNS timeout).
- **No external programs.** Links cannot start a mail program, telnet,
  or an image or PDF viewer for a link (its build has no fork and exec).
- **The terminal size is read once,** at the start: there are no signals,
  so it does not hear about a resized window.
- **One browser at a time is on its own.** On Unix a second `links` hands
  its window to the first through an AF_UNIX socket; LeptOS has none, so
  each one is separate (and keeps its own history until it exits).
- **Ctrl-Z does nothing** (no job control).
- **No compressed transfers** (gzip, brotli): pages come uncompressed.
- **Text mode only.** Links' graphics mode (pictures, fonts) comes later.

## How it is built

The sources are in `third_party/links` (unmodified; see
`third_party/README.md`). There is no configure step: what it would have
found out is written in `src/user/lib/links/config.h`, which also says
what this Unix lacks with Links' own switches (`NO_ASYNC_LOOKUP`,
`NO_FORK_ON_EXIT`, `NO_CTRL_Z`). `src/user/mk/links.mk` builds it into
`liblinks.a`, which only `links` (`src/user/apps/links`) is linked
with (`src/user/apps/links/app.mk`); the pack (`src/packs/links`: manifest and start page) is made from
that program by `mkpack`. It relies on the POSIX layer for an in-process `pipe()`, `select`
and `poll` that wait on the terminal and sockets together, and
`ioctl(TIOCGWINSZ)`.

## Testing

`linkstest` (a boot test) runs `links -version` from the pack; dumps its
start page, then a local page with a
heading, entities, a list and a table; then starts links on a
pseudo-terminal the way the terminal program does and plays the user:
it reads the screen, closes the first-run welcome dialog with Enter,
checks the table comes back, and quits with `q` and Enter. With the
internet it also dumps http://example.com/ and https://example.com/ and
checks that an expired certificate is refused. The boot also runs
`applaunch -n links`, which prints the Terminal command the icon runs.
