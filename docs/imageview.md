# Image Viewer

The Image Viewer shows pictures: PNG, JPEG, GIF (its first frame), BMP,
TGA, PNM (PPM, PGM, PBM) and WebP, up to 50 megapixels. It is a Lua app
(`imageview.lapp`, a `lua-app` pack on `/bin/lua`) on the gfx module.

Start it from its desktop icon (it asks for a picture), from Files (open
a picture), or in a terminal:

```
applaunch imageview                    asks for a picture
applaunch imageview photo.jpg          that picture, and its folder's others
applaunch imageview ~/Pictures         the folder's first picture
```

Files offers the viewer for `.png .jpg .jpeg .jpe .gif .bmp .tga .ppm
.pgm .pnm .pbm .webp`. NetSurf claims some of those too, so the first time
Files asks which app to use (`docs/file_types.md`).

## Looking

A picture opens fitted to the window, and never enlarged past its own
size. The window opens as big as the picture, up to most of the screen;
maximise it for more room.

| Do | To |
|---|---|
| Turn the wheel | zoom in (away from you) or out, keeping the point under the pointer where it is |
| `+` / `-` | zoom in / out around the middle |
| `0` or `F`, Fit | fit to the window again |
| `1`, 1:1, double-click | the actual size (double-click again: fit) |
| Drag, arrows | move a picture bigger than the window |
| Left / Right, PgUp / PgDn, Space / Backspace | the previous / next picture in the folder (Left and Right move a zoomed picture; Ctrl with them always changes picture) |
| Home / End | the first / last picture |
| `R` / `Shift+R`, Turn | turn a quarter clockwise / anticlockwise |
| `H` / `V` | mirror left-right / top-bottom |
| `S`, Slideshow | the next picture every 4 seconds, round the folder; `S` or Esc stops it |
| Del, Delete | move the picture to the Trash (it asks first) |
| Ctrl+C | copy the picture, as it is turned now (`clipboard.md`) |
| Ctrl+O | open another picture |
| Alt+Enter | the file's properties |
| F1 | the keys, in short |
| Esc, `Q` | close |

The folder's pictures come by name, without regard to case. The status
line gives the name, where it is in the folder, the size in pixels and
the format, the zoom, and the file's size.

Turning and mirroring are for looking only: the file stays as it is, and
the next picture comes unturned.

## How it draws

A picture shown smaller than it is is scaled smoothly: each screen pixel
is the average of the picture's pixels it covers (`img:scale`, gfx 1.6;
`docs/lua_api.md`), weighted by their transparency. That takes a moment
for a big photo, so while the zoom is changing the viewer draws quickly
by the nearest pixel and makes the smooth copy once the wheel has rested
for 150 ms. At 100% and above, pixels are drawn as they are, so zooming in
shows them sharp.

A picture takes 4 bytes a pixel in memory: a 12-megapixel photo is 48 MB,
a 50-megapixel one 200 MB, plus the smooth copy. One picture is held at a
time.

## Tests

At every boot `main.lua --test /apps/tests/share/imgtest` lists the
tests pack's pictures, loads them, goes forward and back (and round from
the first to the last), turns, zooms, makes a smooth copy and checks that
a folder without pictures says so. The pack's `tests/*.lua` check its
modules (`lua --test /apps/imageview`). `gfximagetest.lua` checks the image
methods themselves on pictures it makes as PPM and TGA in memory.

Source: `src/packs/imageview/main.lua`, with `src/view.lua` (zoom and
moving) and `src/folder.lua` (the files) beside it; translations in
`src/packs/imageview/locale`.
