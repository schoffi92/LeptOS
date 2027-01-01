# LeptOS GP, the racing game

LeptOS GP is a time trial in a front-engined grand prix car of the early
1960s: you, the clock, and the ghost of your best run. The road is
"pseudo-3D", drawn the way racing games of the 1980s drew it: a list of
flat road segments projected onto the screen one by one, with trees,
stands and straw bales as sprites beside it. Everything, the car
included, is drawn in code from rectangles, trapezoids and ellipses.

It is a Lua application pack, `leptgp.lapp`, installed at `/apps/leptgp`
and run by the system's `/bin/lua` (type `lua-app`; the manifest asks for
Lua 5.5 and the `gfx` 1.3, `audio` 1.0 and `sys` 1.0 modules). The
**LeptOS GP** desktop icon starts it, or `applaunch leptgp`. Everything
is in one script, `src/packs/leptgp/leptgp.lua`. Its text is set in
Racing Sans One (SIL Open Font License, `OFL.txt` beside it), which
ships in the pack and has the accented letters the translations need. The window can be resized and
maximised, and the game draws to whatever size it has.

## The menu

| Row | Choices |
|---|---|
| Track | The Oval "0", Figure Eight "8", or Generated #*number* |
| Laps | 3, 5, 10, 15 |
| Hazards | Off, Some, Many: oil, potholes and rocks on the road |
| Race | start |
| Score table | the ten best times for the track, laps and hazards chosen |
| Settings | the game's volumes and the race keys (see [Settings](#settings)) |
| Quit | |

| Key | What |
|---|---|
| Up, Down | choose a row |
| Left, Right | change it |
| Enter | Race, Score table, Settings or Quit |
| digits, Backspace | on a generated track: type its number (up to six digits) |
| `N` | on a generated track: a new random number |
| Esc | quit |

In the menu, music plays (see [Sound](#sound)).

## Racing

These are the default keys. Throttle, brake, steering, pause, restart
and ghost can be changed in [Settings](#settings).

| Key | What |
|---|---|
| Up or `W` | throttle |
| Down or `S` | brake |
| Left, Right or `A`, `D` | steer |
| `P` | pause (the race also pauses when the window loses the focus) |
| `G` | hide or show the ghost |
| `R` | the same race again, from the grid |
| Esc | asks "Leave the race?": Enter yes, Esc no; after the finish, back to the menu |
| Enter | after the finish: back to the menu |

**A game controller** works too (`gamepads.md`): the first standard pad
plugged in. Its triggers are read by how far they are pressed, and part
throttle holds a lower speed.

| Pad | In a race | In the menus |
|---|---|---|
| Left stick (or the D-pad) | steer, as far as it is pushed | choose (held, it repeats) |
| Right trigger, or A | throttle | |
| Left trigger, or X | brake | |
| A | answers "Leave the race?", the name and the finish | Enter |
| B | Esc | Esc |
| Start | pause | Enter |
| Y | hide or show the ghost | |
| Back | the same race again | Esc |

Crashes into bales and rocks, potholes, oil and the start make the pad
rumble. The menu names the controller in its corner. While a key is being
chosen in Settings, the pad's buttons are not taken, except B, which
cancels.

**The start.** The car waits on the grid, three segments behind the line.
Five red lights come on one by one, 0.8 s apart, then all go out after a
short random hold. The clock starts when they go out. There is no false
start: the car simply does not move before then.

**Laps.** Distance counts only along the road, and there is no reverse
gear, so a lap is done each time the car has covered one more length of
the track. The moment it crosses the line is worked out within the frame,
so times are not rounded to frames. The panel at the top shows the lap,
its time, and then either the total and best lap or, for a few seconds,
the lap just done.

**Checkpoints.** Each lap has four, at its quarters; the fourth is the
line. For three seconds after one, the panel shows the split time,
compared with the same checkpoint of your best valid lap (green ahead,
red behind), and the gap to the ghost.

**Track limits.** The car is off the road when it is wholly on the grass,
which also caps its speed at 35% of the top speed. More than **3 seconds**
off the road in one lap makes that lap invalid:

- "lap invalid" shows in red at once;
- the lap cannot be the best lap, and gives no split times to compare with;
- the finish box shows it greyed out, with an `x`;
- the race total still counts it, but a race with an invalid lap goes in
  no score table and does not become the ghost.

Corners cannot be cut, since only distance along the road counts, so
time off the road is the only rule.

**The car.** Top speed 260 km/h. Bends push the car outwards, by the
square of the speed, so fast bends need a lift or a dab of the brakes.
Straw bales on the outside of bends stop it with a spin.

**Hazards** (menu: Some is about one every 400 m, Many one every 200 m):

| Hazard | What it does |
|---|---|
| Oil (40%) | a slide of 1.5 s: steering at 30%, the bends push twice as hard, and the car drifts on the way it was going |
| Pothole (40%) | speed cut by a quarter, and a jolt |
| Rock (20%) | stops the car with a spin, like a bale |

A track always has the same hazards for the same setting: their places
come from the track's number and the setting. There are none in the first
200 m after the line or on the bridge. Oil and potholes catch the car
once a lap; bales and rocks not again within 0.4 s.

## Settings

The menu's **Settings** screen has the game's volumes and its race keys.
Every change is saved at once; Esc goes back to the menu.

**Audio.** Three volumes, 0 to 100% in steps of 5:

| Volume | What | Default |
|---|---|---|
| Master | everything the game plays | 100% |
| Music | the menu music, times the master | 70% |
| Sound effects | the engine and the race's sounds, times the master | 100% |

Left/Right change the chosen one. The music changes as you listen;
changing the master or the sound effects plays a short chime at the new
level. These are the game's own volumes: the system's volume mixer
(`volumemixerdlg`, see `docs/sound.md`) still has its own volume for the
`leptgp` app, and the master volume of the whole system, on top.

**Controls.** Each race action has a main key and an alternate:

| Action | Main | Alternate |
|---|---|---|
| Throttle | Up | W |
| Brake | Down | S |
| Steer left | Left | A |
| Steer right | Right | D |
| Pause | P | -- |
| Restart | R | -- |
| Ghost | G | -- |

On a key row, Left/Right choose the main or the alternate slot, Enter
waits for a key (Esc cancels), and Backspace or Delete clears the slot.
**Reset controls to defaults** puts all of them back.

- A key belongs to one slot: binding it elsewhere takes it out of its old
  slot, and the screen says so ("W moved from Throttle").
- Throttle, brake and steering always keep at least one key: clearing or
  taking away the last one is refused.
- Esc and Enter cannot be bound: they run the menus and the race's
  questions. Super cannot either: it belongs to the desktop.
- The keypad's arrows (with Num Lock off) do what the arrow keys are
  bound to.

The race's key hint at the bottom of the screen shows the bound keys.

**The settings file** is `$LOCALAPPDATA/leptgp/settings` (or
`~/.config/leptgp/settings`), beside the scores:

```
# LeptOS GP settings 1
master=100
music=70
sfx=100
key.up=0x148,0x11
key.pause=0x19,-
```

A key is its set-1 scancode, plus 0x100 for an "extended" key (the arrows,
Home, End, Insert, Delete, PgUp, PgDn, Right Ctrl, Alt Gr, KP / and KP
Enter): the Up arrow is `0x148`, keypad 8 is `0x48`. Each `key.` line has
the main and the alternate key, `-` for an empty slot. A line that does
not parse keeps its default; a key listed twice keeps its first place;
an action left without any key at all gets its default keys back.

## Tracks

- **The Oval "0"**: two straights and two long bends, about 3 km.
- **Figure Eight "8"**: a bow tie crossing itself, one straight bridged
  over the other, about 3.7 km.
- **Generated #*number***: the number seeds the random numbers that shape
  it, so a number always gives the same track (and its own score tables).
  It has 6 to 11 corners placed round a circle at increasing angles, so
  the outline never crosses itself, each at its own distance from the
  middle and with its own radius. Gentle hills come from three waves
  round the lap. Each track also rolls once for:
  - a **right angle** (20%): one corner of exactly 90 degrees, with a
    tight radius;
  - a **hairpin** (10%): a finger pushed out from the longest edge, ending
    in one 180 degree bend. Track #17 has one.

  Generated tracks run from about 2.2 to 5.6 km.

A track is a closed polygon whose corners are rounded off with arcs. It
is cut into segments of 2.4 m, each with its own turn and height. The
minimap in the top right corner is drawn from the same segments.

## Score tables

The ten best times for each track, lap count and hazard setting (a
generated track by its number). When a race's time makes its table, the
finish box asks for a name:

- it starts as your login name, then the last name you typed;
- up to 16 characters; Backspace edits;
- Enter keeps it and opens the table with your row marked;
- Esc skips.

Otherwise the box says why not: "not in the top ten", or "an invalid
lap: no score".

The table screen (the menu's **Score table**, or after keeping a time)
shows place, name, total, best lap and date. Left/Right change the laps
shown, Up/Down the hazard setting, Esc or Enter go back.

The times are kept in `$LOCALAPPDATA/leptgp/scores`, or
`~/.config/leptgp/scores` when that is not set (applaunch passes no
environment, so from the desktop it is usually the second). It is a text
file, one line per time, with fields split by tabs:

```
# LeptOS GP scores 1
generated:17:3:Many	240513	78890	2026-12-14	Anna
oval:-:3:Off	131067	42730	2026-12-14	Anna
```

The fields are the key (`track:number:laps:hazards`, the number `-` for
the oval and the eight), the total in milliseconds, the best lap in
milliseconds, the date, and the name. Lines that do not parse are
skipped; each key keeps its best ten when the file is written again.
Without a folder to write to, times are kept only until the game quits.

## The ghost

The best clean race on each track, lap count and hazard setting drives
again as a pale blue car. It starts as the lights go out and disappears
when its race is over. A race becomes the ghost when it has no
invalid lap and is faster than the stored ghost (or there is none),
whether or not a name was typed for it. The ghost is drawn among the
road's sprites in depth order, so trees and stands hide it as they should,
and it glides along within a segment instead of jumping one segment at a
time. `G` hides it.

While racing, the gap to the ghost shows for three seconds after each
checkpoint: `ghost -0.42` (green) is ahead of it, `+0.42` (red) behind.

Each ghost is a file in `leptgp/ghosts/` beside the scores, named after
the key with the colons made underscores (`oval_-_3_Off`). It holds
little-endian binary:

| Field | Type |
|---|---|
| `LGPG1\n` | 6 bytes, the magic |
| the race's total, ms | u32 |
| checkpoints passed (4 a lap) | u16 |
| samples | u32 |
| each checkpoint's time from the start, ms | u32 each |
| each sample: distance along the road from the grid, in world units (6 to the metre) | i32 |
| and the place across the road, in 1/10000 of its half-width (0 is the middle) | i16 |

There are ten samples a second. A 3-lap race on the oval makes about
8 KB.

## Achievements

The game has nine achievements (libgame, `require "game"`: see
[games.md](games.md) and the `game` module in [lua_api.md](lua_api.md)).
Each shows a toast with its badge when it is unlocked; the Games app
lists them all.

| Achievement | For |
|---|---|
| Out of the pits | a whole lap |
| Chequered flag | a finished race |
| Clean sheet | a race with every lap within the track limits |
| Faster than your shadow | finishing ahead of the ghost |
| Grand tour | a race on each of the three kinds of track (the oval, the eight, a generated one) |
| Centurion | a hundred laps in all |
| Endurance | a fifteen-lap race |
| Through the storm | a race with hazards on Many |
| Scenic route (hidden) | a lap lost to the track limits |

They are declared in `achievements.json` in the pack, with their
translations; the player's own record (and the stats `laps`, `races` and
`tracks`, a bit for each kind of track) is in
`~/.local/share/games/leptgp/`. Run by hand, outside its pack, the game
plays the same without them.

## Sound

The game plays through one audio stream, named `leptgp`, so the volume mixer lists it
under that name. Without the audio service the game is silent and works
as before.

**In the menu: music.** The game streams `share/leptgp/music.raw`: raw
signed 16-bit little-endian samples, 22050 Hz, mono, with no header. It
plays round and round, and stops when a race starts. Lua has no decoder
for MP3 or WAV, so the music is made when the game is built.

The music is the game's own, part of LeptOS under its licence: a
16-bar surf-rock loop in E at 152 beats a minute, about 25 s (1.1 MB).
The host tool `tools/mkmusic` holds it as notes (chords, a lead line,
the bass steps and the drum pattern, at the top of `mkmusic.c`) and
plays them:

```
mkmusic <out.raw> [rate]            # 22050 Hz by default
```

- lead and bass are plucked strings (Karplus-Strong, tuned to the cent
  with an allpass), the lead with a dotted-eighth echo;
- an organ plays the chords on the off-beats;
- kick, snare and hi-hat are made from sines and noise.

It plays the loop twice and keeps the second, so the strings and the
echo still ringing at its end are heard at its start too, and the loop
joins up without a click. The output is the same on every build.

Other music can be used instead: a 16-bit PCM WAV, any rate and
channels, converted by the host tool `tools/mkpcm`, which mixes it down
to mono and resamples it:

```
make LEPTGP_MUSIC_WAV=path/to/other.wav
```

**In a race: the engine and the effects**, made up sample by sample in
Lua:

- the engine: a narrow pulse, a sawtooth and a little noise. Five gears
  each carry the revs from about 45 to 190 Hz, dropping back after a
  change up. It is louder on the throttle, and idles on the grid (try the
  throttle while the lights come on);
- tyres: a squeal on oil and in a spin, a rumble on the grass;
- a thump on potholes, a crash on bales and rocks;
- a beep for each start light, a higher one when they go out, a chime at
  each checkpoint and lap, a buzz when a lap turns invalid.

audiod's ring holds about 0.37 s of the stream. The music keeps it full;
the engine keeps only about 0.12 s queued, so what you hear follows the
car closely. Pausing or the "Leave the race?" question mutes it.

The stream plays at the game's own volumes (see [Settings](#settings)):
the master times the music in the menu, the master times the sound
effects in a race, set as the stream's volume. The settings screen's
chime plays on a short second stream of the same name, at the sound
effects' volume, while the music goes on.

## Files

| Path | What |
|---|---|
| `src/packs/leptgp/leptgp.lua` | the game |
| `src/packs/leptgp/manifest.json` | the pack manifest |
| `src/packs/leptgp/pack.mk` | builds `leptgp.lapp`, and `music.raw` with mkmusic (or mkpcm) |
| `third_party/fonts/racingsansone/RacingSansOne-Regular.ttf` | the typeface (by Pablo Impallari and Rodrigo Fuenzalida) |
| `src/packs/leptgp/OFL.txt` | its licence, the SIL Open Font License 1.1 |
| `src/packs/leptgp/achievements.json` | the achievements, in four languages |
| `src/packs/leptgp/badges/` | their badges, drawn by `tools/badges.py leptgp` |
| `tools/mkmusic/mkmusic.c` | the menu music: its notes and instruments, a host tool (`mk/tools.mk`) |
| `tools/mkpcm/mkpcm.c` | WAV to raw PCM, for other music, a host tool (`mk/tools.mk`) |
| `$LOCALAPPDATA/leptgp/scores` | the score tables |
| `$LOCALAPPDATA/leptgp/ghosts/` | the ghosts |
| `$LOCALAPPDATA/leptgp/settings` | the volumes and the race keys |
| `~/.local/share/games/leptgp/` | achievements, stats and time played (libgame) |
