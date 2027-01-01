-- gfximagetest.lua - boot self-test of gfx 1.6's images: size, pixel,
-- rotate, flip and scale, on small pictures made here as PPM (P6) and TGA
-- (with alpha) files in a string; and gfx 1.7's img:savepng and
-- gfx.screenshot.

local gfx = require "gfx"
local ok = true

local function check(cond, what, got)
  print(("gfximagetest: %s %s (got %s)"):format(cond and "PASS" or "FAIL", what, tostring(got)))
  ok = ok and cond
end

-- A width x height picture: f(x, y) gives r, g, b of each pixel.
local function ppm(w, h, f)
  local t = { ("P6\n%d %d\n255\n"):format(w, h) }
  for y = 0, h - 1 do
    for x = 0, w - 1 do t[#t + 1] = string.char(f(x, y)) end
  end
  return table.concat(t)
end

local function rgb(img, x, y)
  local r, g, b = img:pixel(x, y)
  return ("%d,%d,%d"):format(r or -1, g or -1, b or -1)
end

check(tonumber(gfx._VERSION) >= 1.7, "gfx version 1.7 or later", gfx._VERSION)

-- 3 x 2: red green blue / white black grey
local colours = { [0] = { {255,0,0}, {0,255,0}, {0,0,255} }, [1] = { {255,255,255}, {0,0,0}, {128,128,128} } }
local img, w, h, fmt = gfx.loadimage(ppm(3, 2, function(x, y) return table.unpack(colours[y][x + 1]) end))
check(img and w == 3 and h == 2 and fmt == "PNM", "a 3x2 PPM loads", tostring(w) .. "x" .. tostring(h) .. " " .. tostring(fmt))
check(select(2, img:size()) == 2 and img:size() == 3, "img:size", img:size())
check(rgb(img, 2, 0) == "0,0,255" and select(4, img:pixel(0, 0)) == 255, "img:pixel", rgb(img, 2, 0))
check(img:pixel(3, 0) == nil and img:pixel(-1, 0) == nil, "img:pixel outside gives nothing", img:pixel(3, 0))

img:rotate(1)                           -- clockwise: 2 x 3, the bottom-left (white) at the top-left
check(img:size() == 2 and select(2, img:size()) == 3, "rotate 1 turns 3x2 into 2x3", img:size())
check(rgb(img, 0, 0) == "255,255,255" and rgb(img, 1, 0) == "255,0,0" and rgb(img, 1, 2) == "0,0,255",
      "rotate 1 is clockwise", rgb(img, 0, 0) .. " " .. rgb(img, 1, 0) .. " " .. rgb(img, 1, 2))
img:rotate(-1)
check(rgb(img, 0, 0) == "255,0,0" and rgb(img, 2, 1) == "128,128,128", "rotate -1 undoes it", rgb(img, 2, 1))
img:rotate(2)
check(rgb(img, 0, 0) == "128,128,128" and rgb(img, 2, 1) == "255,0,0", "rotate 2 is upside down", rgb(img, 0, 0))
img:rotate(2):flip("h")
check(rgb(img, 0, 0) == "0,0,255" and rgb(img, 2, 1) == "255,255,255", "flip h mirrors left-right", rgb(img, 0, 0))
img:flip("h"):flip("v")
check(rgb(img, 0, 0) == "255,255,255" and rgb(img, 0, 1) == "255,0,0", "flip v mirrors top-bottom", rgb(img, 0, 0))
check(not pcall(img.flip, img, "x"), "flip takes only h or v", "")

-- Scaling down averages: 4x4 black and white columns into 2x2 is grey.
local stripes = gfx.loadimage(ppm(4, 4, function(x) local v = x % 2 == 0 and 255 or 0; return v, v, v end))
local small = stripes:scale(2, 2)
check(small:size() == 2 and rgb(small, 0, 0) == "128,128,128" and rgb(small, 1, 1) == "128,128,128",
      "scale down averages", rgb(small, 0, 0))
check(stripes:size() == 4 and rgb(stripes, 0, 0) == "255,255,255", "scale leaves the original", rgb(stripes, 0, 0))
-- 4x1 into 1x1: the mean; 1x1 up to 3x3: the same colour everywhere.
local row = gfx.loadimage(ppm(4, 1, function(x) return x * 60, 0, 0 end))
check(rgb(row:scale(1, 1), 0, 0) == "90,0,0", "scale to one pixel is the mean", rgb(row:scale(1, 1), 0, 0))
local dot = gfx.loadimage(ppm(1, 1, function() return 10, 20, 30 end))
local big = dot:scale(3, 3)
check(rgb(big, 0, 0) == "10,20,30" and rgb(big, 2, 2) == "10,20,30", "scale up of one pixel", rgb(big, 2, 2))
-- Up 2x: bilinear between two pixels gives the steps in between.
local two = gfx.loadimage(ppm(2, 1, function(x) return x * 200, 0, 0 end))
local wide = two:scale(4, 1)
check(rgb(wide, 0, 0) == "0,0,0" and rgb(wide, 1, 0) == "50,0,0" and rgb(wide, 2, 0) == "150,0,0" and rgb(wide, 3, 0) == "200,0,0",
      "scale up is bilinear", rgb(wide, 1, 0) .. " " .. rgb(wide, 2, 0))

-- Transparent pixels do not bleed colour: a 32-bit TGA (BGRA, top row
-- first), red opaque beside green fully transparent.
local tga = string.char(0, 0, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2, 0, 1, 0, 32, 0x28)
          .. string.char(0, 0, 255, 255, 0, 255, 0, 0)
local half = assert(gfx.loadimage(tga))
local r, g, b, a = half:scale(1, 1):pixel(0, 0)
check(r == 255 and g == 0 and a == 128, "alpha-weighted average", ("%s,%s,%s,%s"):format(r, g, b, a))

-- The pixel limit.
local big_header = "P6\n4000 3000\n255\n"          -- 12 megapixels, only the header
local none, err = gfx.loadimage(big_header)
check(none == nil and err, "over 8 megapixels refused by default", err)
check(not pcall(gfx.loadimage, "x", 0) and not pcall(gfx.loadimage, "x", 60000000), "the limit is 1..50 million", "")
check(not pcall(img.scale, img, 0, 5) and not pcall(img.scale, img, 20000, 1), "scale's sizes are checked", "")

-- gfx 1.7: save as PNG and read it back; a screenshot.
local pic = gfx.loadimage(ppm(5, 4, function(x, y) return x * 50, y * 60, 7 end))
local saved, serr = pic:savepng("/tmp/gfximagetest.png")
local f = io.open("/tmp/gfximagetest.png", "rb")
local back = f and gfx.loadimage(f:read("a"))
if f then f:close() end
check(saved and back and back:size() == 5 and rgb(back, 4, 3) == "200,180,7", "img:savepng, read back", serr or (back and rgb(back, 4, 3)))
os.remove("/tmp/gfximagetest.png")
local _ok_, perr = pic:savepng("/no/such/dir/x.png")
check(_ok_ == nil and perr, "img:savepng to a missing folder", perr)
local shot, sw, sh = gfx.screenshot()
local mw, mh = select(2, gfx.modes())
check(shot and sw == mw and sh == mh and shot:size() == mw, "gfx.screenshot: the whole screen", ("%sx%s"):format(sw, sh))
check(not pcall(gfx.screenshot, "nonsense"), "gfx.screenshot's kind is checked", "")

print(ok and "gfximagetest: all image checks passed" or "gfximagetest: FAILED")
