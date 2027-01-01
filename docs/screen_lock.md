# The screen lock

The lock screen covers the session until its user types their password.
The programs underneath keep running, but no key or click reaches them.

| How it locks | |
|---|---|
| Super+L | at once |
| the desktop's right-click menu, "Lock" | at once |
| idle | after the minutes chosen in the Display settings ("Lock after idle minutes", 0 = never, the default) |

The lock screen shows a big clock and the date, in the user's language,
and the user's name with a password field:
- **Enter** or **Unlock** checks the password. A wrong one says so and
  empties the field; Esc empties it too.
- **Switch user** ends the session and goes back to the login screen.

While it is up, no window switching and no screenshot keys work.

## How it works

Three programs share the work:
- **The display server** sees every key and mouse movement.
- **The desktop** decides when to lock.
- **The greeter** (root, the login screen) draws the lock screen and checks
  the password. It is the one that already checks passwords at login, so
  the session itself never sees the password.

1. **Super+L.** The display server passes it on to the desktop window as
   `WIN_EVENT_HOTKEY` (`WIN_HOTKEY_LOCK`), the way Super+E and PrtSc
   reach it.
2. **Asking the greeter.** The desktop sends the greeter `GREETER_MSG_LOCK`
   (`rat/greeter.h`). The greeter accepts it only from its own session's
   processes.
3. **The cover.** The greeter opens a full-screen window and takes the
   input grab (`WIN_GRAB`, root only). The server then sends every key and
   click to that window alone and ignores Alt+Tab and the other shortcuts.
   The password is checked with `auth_check`, as at login. The window
   wakes once a minute for the clock.
4. **The idle lock.** The display server notes the time of every key and
   mouse movement. VirtualBox's mouse integration counts too, since it
   moves the pointer through `WIN_POINTER`.
   - Every 10 seconds the desktop asks `WIN_IDLE` (`gfx_idle_ms`, libgfx
     2.4) how long it has been. Only the session's user and root may ask.
   - It compares that with `lock_after` in `~/.config/display`, which it
     reads each time, so a new choice counts at once.
   - It locks once per absence: the password typed to unlock makes the
     idle time small again, and only then is the idle lock armed again.

The setting is a line in `~/.config/display` (`lib/displaycfg.c`):

```
width=1280
height=1024
lock_after=10
```

The Display settings show it on every screen, even one with only one
resolution.

## Limits

- Watching a video counts as idle: nothing tells the desktop that a
  player is busy. Leave `lock_after` at 0, or long enough, for films.
- There is no screen blanking or power saving: the lock screen stays lit.

## Tests

- `modetest` (a boot test): `lock_after` is written and read back, and
  `WIN_IDLE` grows while nobody types.
- By hand in VirtualBox: Super+L, a wrong and then the right password,
  and `lock_after=1` locking after a minute.
