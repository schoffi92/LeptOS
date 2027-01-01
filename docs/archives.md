# Archives

Archives looks inside zip, tar, tar.gz (`.tgz`) and gzip (`.gz`) files,
unpacks all of one or what is selected, opens a file from inside, and
packs a folder into a new archive. It is a Lua app (`archives.lapp`, a
`lua-app` pack on `/bin/lua`); the work is done by the system's own
tools, `unzip`, `zip`, `tar` and `gzip` (`docs/commands.md`), run
through `io.popen`.

```
applaunch archives                           asks for an archive
applaunch archives photos.zip                that one
applaunch archives --pack out.zip path...    pack, then show the new archive
```

Files opens `.zip .tar .tgz .gz` with it (a `.tar.gz` too: its last
extension is `.gz`). The EPUB reader keeps `.epub`, a zip inside.

## Using it

The archive is shown as folders, the way Files shows a disk: Name, Size
(unpacked) and Modified. A folder that the archive only implies (it holds
`a/b/c.txt` without an entry for `a/`) is shown all the same. Zip dates of
1980-01-01 00:00, zip's zero (LeptOS's own `zip` writes it for a file
whose time is not known), are left blank.

| Do | To |
|---|---|
| Double-click, Enter | go into a folder; open a file |
| `..`, Backspace | back up a folder |
| Click, Ctrl+click, Shift+arrows | select one; add or take one away; select along |
| Ctrl+A | select all in the folder |
| Extract, Ctrl+E | unpack what is selected (a folder with all under it) into a folder you choose |
| Extract all | unpack the whole archive |
| Open..., Ctrl+O | open another archive |
| New..., Ctrl+N | pack a folder: choose it, then name the archive |
| Wheel | scroll |
| Esc | close |

Unpacking keeps the paths inside the archive: `etc/pkg` selected and
unpacked into `/tmp` becomes `/tmp/etc/pkg`. When some of the files are
already there, Archives asks once whether to replace them; "No" keeps
the ones that are there and unpacks the rest. The tools refuse names with
`..` and take the leading `/` off, so nothing lands outside the folder
chosen.

Opening a file from inside unpacks it alone into a folder of its own
under `/tmp` and hands it to `/bin/open`, as Files would; that folder
goes when Archives closes.

A new archive's kind comes from the name given: `.zip`, `.tar.gz` or
`.tgz`, or `.tar`; any other name gets `.zip` added. A zip holds what
`zip -r` takes (deflated, or stored when that is not smaller); a tar
keeps owners only when made by root.

## Limits

- The tools run one at a time while the window waits: a big archive
  shows "Extracting..." until it is done.
- No adding to or deleting from an existing archive (`zip` makes a new
  one each time), no encrypted zips, no zip64 (4 GiB at most), no other
  kinds (7z, rar, xz, bzip2).
- Names with `* ? [` in a zip are matched exactly and as patterns, so
  extracting `a[1].txt` may take `a1.txt` along.

## For programs: popen, system, io.popen

Archives is the first app on libc 2.4's `popen`, `pclose` and `system`
(`src/user/posix/popen.c`). LeptOS has no `fork`; these start
`/bin/sh -c command` with `posix_spawn`, its standard output (`"r"`) or
input (`"w"`) on a pipe, and `pclose` and `system` give the shell's wait
status. In Lua, `io.popen` and `os.execute` are built on them
(`docs/lua_api.md`):

```lua
local p = io.popen("tar tvf " .. q(path) .. " 2>&1")
for line in p:lines() do ... end
local ok, how, code = p:close()     -- true, "exit", 0  or  nil, "exit", 2
```

where `q` quotes a word for the shell: `"'" .. s:gsub("'", "'\\''") .. "'"`.

## Tests

At every boot `archives.lua --test` packs a small tree (a file with a
quote in its name, a 50 KB file three folders down) as `.zip`, `.tar.gz`
and `.tar`; lists each and checks the folders; unpacks all, one folder,
and one file kept or replaced; then a `.gz`, a damaged zip and a name of
an unknown kind. `posixtest` checks `popen` reading and writing, a
pipeline, exit statuses and `system`; `luatest` checks `io.popen` and
`os.execute`.

Source: `src/packs/archives/archives.lua`; translations in
`src/packs/archives/locale`.
