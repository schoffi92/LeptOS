# Jukebox

The Jukebox is LeptOS's music player: a Lua app (`jukebox.lapp`, a
`lua-app` pack on `/bin/lua`) with two windows, the player and the
playlist. It plays MP3, FLAC, Ogg Vorbis and WAV files through
`libaudiodec`, the same decoders the `play` command uses, and internet
radio: MP3 and Ogg Vorbis stations over http and https (see Radio).

Start it from its desktop icon, from Files (open a sound file or an
`.m3u` playlist), or in a terminal:

```
applaunch jukebox                       the last playlist, as it was left
applaunch jukebox song.mp3 other.flac   ... with these added; the first plays
applaunch jukebox party.m3u             that playlist instead; it plays
```

Files offers the Jukebox for `.mp3 .flac .ogg .oga .wav .m3u .m3u8`. The
`play` command claims the sound files too, so the first time Files asks
which app to use (`docs/file_types.md`). A file already in the list plays
where it is; it is not added twice. Each start is a Jukebox of its own:
opening a second file while one runs starts a second player.

## The player

| Part | What it does |
|---|---|
| Title | the track's number and name, scrolling when it does not fit; a file that will not open shows why, in red. A station: its name and the song playing |
| Spectrum | 16 bars of what is heard now, low notes on the left. A click switches to a level meter (left and right, red near full scale) and back |
| Time | elapsed / total, the state (Playing, Paused, Stopped), the track's place in the list. A station: LIVE, Connecting... or Buffering n%, its place among the stations |
| Seek bar | click or drag to jump (dimmed for a station: it cannot seek) |
| Buttons | previous, play, pause, stop, next; the equalizer, the playlist, repeat, shuffle |
| Volume | the player's own volume (also in the volume mixer, as `jukebox`) |

Repeat goes off, all (the list starts again), one (the track again).
With repeat off, playback stops after the last track. Shuffle plays the
list in a random order, starting with the current track. Previous goes to
the start of the track first if more than 3 seconds have played.

### Keys

| Key | Does |
|---|---|
| Space | play / pause |
| S | stop (back to the start of the track) |
| N, P | next, previous track |
| Left, Right | 5 seconds back, forward |
| Up, Down | volume |
| R | repeat: off, all, one |
| U | shuffle on / off |
| L | show / hide the playlist |
| E | show / hide the equalizer |

## The equalizer

The equalizer button or E opens it, to the left of the player. Ten
sliders, 31 Hz to 16 kHz, each -12 to +12 dB, change what is heard
within a moment, files and stations alike (while the window is open the
player keeps less sound ahead, about 0.2 s, so a change is heard soon).
The line over them is what the settings do, the preamp included.

| Part | What it does |
|---|---|
| On | the equalizer on or off. Moving a slider or choosing a preset turns it on |
| Auto | the preamp follows the largest boost: +6 dB somewhere lowers everything by 6 dB, so a loud track does not clip |
| Reset | every slider and the preamp to 0 dB (Flat) |
| Pre | the preamp, -12 to +12 dB. Moving it turns Auto off |
| < > | the previous, next preset, applied at once. The box shows its name, or Custom once a slider has moved |
| Save as | keeps the settings as a preset of your own (a name used again replaces it; not a built-in name) |
| Delete | removes a preset of your own (it asks first) |

Built-in presets: Flat, Rock, Pop, Jazz, Classical, Bass boost, Treble
boost, Vocal. The sliders follow a drag or the mouse wheel.

| Key (in the equalizer) | Does |
|---|---|
| Left, Right, Tab | the slider before, after |
| Up, Down | 1 dB more, less |
| Home | 0 dB |
| PgUp, PgDn | the previous, next preset |
| O, A | On, Auto |

The other keys work as in the player (Space, S, N, P, E ...). Closing
the window only hides it. The equalizer, its preset and whether its
window was open are kept in the settings.

## The playlist

Shown and hidden with the list button or L. Closing it only hides it;
closing the player quits. It opens under the player and can be resized
or maximised. It has two tabs, **Files** (this section) and **Radio**
(the next); Tab switches between them, and each keeps its own selection
and scroll.

Each row has the number, the title (the file name without its
extension), and the length. An MP3 shows its length once it has played:
the file does not say it, and learning it means decoding the whole file.
The track playing is in the accent colour, with `>` while it plays.

| Mouse | Does |
|---|---|
| click | selects a track |
| Shift+click, Ctrl+click | selects a range, adds or removes one |
| double click | plays it |
| scroll bar | pages, or drag the thumb |

| Key | Does |
|---|---|
| Up, Down, PgUp, PgDn, Home, End | move (Shift extends the selection) |
| Enter | play the track |
| Del | remove the selected tracks |
| Ctrl+Up, Ctrl+Down | move the selected tracks up or down |
| Ctrl+A | select all |
| Tab | the other tab |
| Space, S, N, P, Left, Right, R, U, L | as in the player |

The buttons:

- **Add files**: one sound file, chosen in the file dialog.
- **Add folder**: every sound file in a folder (not its subfolders), sorted
  by name.
- **Remove**: the selected tracks. Removing the one that plays stops it.
- **Clear**: empty the list.
- **Open...**: an `.m3u` playlist, in place of the list.
- **Save...**: the list as an `.m3u` (the extension is added if missing).

The file dialogs are modal: while one is open, nothing tops up the sound,
so it stops and goes on afterwards.

## Radio

The Radio tab lists the stations: the built-in ones first, then yours
(marked "yours"). Double click, Enter or **Play** plays one.

| Built-in station | Stream |
|---|---|
| SomaFM Groove Salad, Drone Zone, Secret Agent | `https://ice1.somafm.com/...-128-mp3` |
| Radio Paradise | `https://stream.radioparadise.com/mp3-128` |
| FIP, FIP Jazz | `https://icecast.radiofrance.fr/...-midfi.mp3` |

- **Add station...** asks for an address: the stream itself, or a
  playlist link (`.m3u`, `.pls`, as station web sites offer), which is
  read for its first stream. It waits for the station's answer (at most
  10 seconds). The new station is called by its host name until it plays
  and says its own name.
- **Remove** (or Del): the selected stations of yours. The built-in ones
  stay.

While a station plays, the player shows its name and the song playing,
as the station sends it, and LIVE in place of the time. Connecting...
and Buffering n% show while it waits (about 2 seconds of sound are
gathered first, and 1 second again if the network falls behind).

- **Pause** stops the station; Play connects again and goes on live, not
  where it stopped.
- **Next** and **Previous** go through the stations; shuffle and repeat
  are for the files.
- A station that cannot be reached, or sends AAC or Opus, stops with the
  reason in the title. A connection that drops is tried again up to
  three times. Choosing a track in the Files tab plays the files again.

Station sites differ in what they send: an MP3 or Ogg Vorbis stream
plays; HLS (`.m3u8` of segments), AAC and Opus do not.

## Files

| File | What |
|---|---|
| `~/.config/jukebox/settings` | `volume`, `shuffle`, `repeat`, `view` (spectrum or meter), `playlist` (shown), `track`, `source` (file or radio), `tab`, `station` (its URL), `eq` (on), `eq_gains` (10 numbers), `eq_pre`, `eq_auto`, `eq_preset` (a built-in one by its English name; empty: Custom), `eq_window` (shown): `key=value` lines |
| `~/.config/jukebox/eq.presets` | your equalizer presets |
| `~/.config/jukebox/last.m3u` | the playlist |
| `~/.config/jukebox/stations.m3u` | your stations |
| `/apps/jukebox/share/jukebox/stations.m3u` | the built-in stations |

The settings and the playlist are written when the player closes, your
stations when one is added, renamed (its own name learnt) or removed.
Stations are an M3U of URLs; `#EXTINF:-1,Name` names the next one (a
station of yours without it is still waiting to learn its name).

Playlists are M3U files:

```
#EXTM3U
#EXTINF:215,Song title
/home/jack/Music/song.mp3
```

`#EXTINF` gives the length in seconds (-1 if unknown) and the title shown.
A relative path is taken from the playlist's folder; Windows line ends
are fine. `.m3u8` is read the same way (UTF-8).

Presets are one a line: the 10 gains, the preamp and Auto (1 or 0), then
the name. Empty lines, `#` comments and lines that do not fit are skipped:

```
5 4 3 1 -1 -1 1 3 4 5 0 1 My rock
-2 0 0 0 0 0 0 0 3 6 -4 0 Late night
```

## How it works

- **Decoding:** `audio.load` (Lua `audio` 1.1) opens a decoder. The main
  loop waits for events with `gfx.wait(20)` (gfx 1.5: the events of both
  windows, each with `e.window`). After each event it tops up the sound
  stream with as many frames as `s:space()` says fit, so `write` never
  waits.
- **The time and the spectrum** follow what is heard, not what was
  decoded: they are the frames written less those still waiting in the
  stream's ring. The spectrum is `audio.levels`, an FFT in C, over the
  last 1024 frames heard.
- **Pause and seek** close the stream, dropping what waits in the ring, so
  both take effect at once. The decoder then goes back to what was heard.
- **A track's end** waits for the ring to play out before the next track
  starts.
- **Radio:** `audio.radio` (Lua `audio` 1.2) downloads and decodes in
  threads of its own; the loop reads what is ready, as from a decoder,
  and writes it to the stream in the same way, so the spectrum works
  alike. `audio.resolve` reads a playlist link when a station is added.
- **The equalizer:** each stream gets an `audio.eq` (Lua `audio` 1.3, in
  C) for its rate and channels; every chunk passes through it on its way
  to the stream. The window is `eqwin.lua`, beside `jukebox.lua`.
- **Look:** it draws in the user's theme (`gfx.theme`) and font
  (`w:uifont`), and follows a change of theme (the `look` event).
- **Source:** `src/packs/jukebox/jukebox.lua` and `eqwin.lua`. Its translations are in
  `src/packs/jukebox/locale` (domain `jukebox`: English, Hungarian,
  German, French).

## Testing

The boot tests (`tests.list`) run `jukebox.lua --test` with an MP3, a FLAC, an
Ogg and a WAV. It checks, as PASS lines:

- each file plays, shows its tone in the spectrum, keeps time, pauses and
  seeks;
- repeat off, all and one at the end of the list; shuffle; the volume
  limit; stop;
- the playlist: the window, saving and opening `.m3u` (relative paths,
  CRLF, titles), Add folder, moving and removing tracks;
- the settings saved and read back, and files and playlists given on the
  command line;
- the radio without a network: the built-in stations, the tab, a non-http
  address refused, your stations saved and read back, built-in ones not
  removable, a station nobody answers ending in an error;
- the equalizer: the window (E), the sliders (their ends, a drag, the
  keys), the stream's filter following them, a tone heard louder or
  quieter (with and without Auto), the ring kept short, Reset; presets
  (stepping round, Custom, Save as, Delete, a presets file written and
  read back, bad lines skipped) and the settings read back.

Then `radioserve` (tests pack), a pretend station on 127.0.0.1, runs
`jukebox.lua --radio-test <port>`: a station added from its playlist
link (and a 404 refused), it plays with its song titles and the
spectrum, learns its name, pauses, plays again, and stops when the server
ends the stream. Without a network card there is no loopback either, and
`radioserve` says SKIP.

It works in `/tmp`, never in the user's settings. Tried in VirtualBox on
AC'97 and HD Audio, and the radio with SomaFM, Radio Paradise and FIP
over https.

## Not yet

- Titles and artists from tags (ID3, Vorbis comments): `libaudiodec` reads
  none.
- Gapless playback, crossfade; AAC and Opus (files and
  stations), HLS stations, FLAC-in-Ogg stations.
- Renaming a station, or a directory of stations to search.
