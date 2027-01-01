-- cliptest.lua - the clipboard from Lua: sys (text), gfx (pictures) and
-- audio (sounds). Run by cliptest, which has a clipd running, and by the
-- simulator's sim-check (with a picture of its own: the argument).
local sys, gfx, audio = require "sys", require "gfx", require "audio"
local ok = true
local function check(cond, what, got)
  print(("cliptest.lua: %s %s (got %s)"):format(cond and "PASS" or "FAIL", what, tostring(got)))
  ok = ok and cond and true or false
end

local long = ("0123456789abcdef"):rep(256)
check(sys.setclipboard(long) and sys.clipboard() == long, "4096 bytes of text", #(sys.clipboard() or ""))
local r, why = sys.setclipboard(long .. "x")
check(not r and sys.clipboard() == long, "4097 are refused, the text stays", why)
r, why = sys.setclipboard("a\0b")
check(not r and sys.clipboard() == long, "a zero byte is refused", why)
check(gfx.clipimage() == nil, "text is no picture", gfx.clipimage())
check(audio.clipboard() == nil, "nor a sound", audio.clipboard())

local f = assert(io.open(... or "/apps/tests/share/imgtest/pngtest.png", "rb"))
local img, w, h = gfx.loadimage(f:read("a"))
f:close()
check(img:copy() == true, "img:copy", w .. "x" .. h)
local back, bw, bh = gfx.clipimage()
local same = back and bw == w and bh == h
for y = 0, h - 1, 7 do
  for x = 0, w - 1, 5 do
    local r1, g1, b1, a1 = img:pixel(x, y)
    local r2, g2, b2, a2 = back:pixel(x, y)
    same = same and r1 == r2 and g1 == g2 and b1 == b2 and a1 == a2
  end
end
check(same, "gfx.clipimage: the same pixels", tostring(bw) .. "x" .. tostring(bh))
check(back:rotate(1) and select(1, back:size()) == h, "it can be turned, like any image", back:size())
check(sys.clipboard() == nil, "a picture is no text", sys.clipboard())

local t = {}
for i = 1, 2000 do t[i] = string.pack("<i2", math.floor(12000 * math.sin(i / 9))) end
local pcm = table.concat(t)
check(audio.setclipboard(pcm, 22050, 2) == true, "audio.setclipboard", #pcm)
local d = audio.clipboard()
local info = d and d:info() or {}
check(info.rate == 22050 and info.channels == 2 and info.frames == 1000, "audio.clipboard: a decoder",
      ("%s Hz, %s channels, %s frames"):format(info.rate, info.channels, info.frames))
sys.setclipboard("something else")           -- the decoder keeps its own copy
check(d and d:read(5000) == pcm, "... of the same samples", d and #pcm)
if d then d:close() end
check(not pcall(audio.setclipboard, "abc", 22050, 1), "half a sample is an error", "error")

print(ok and "cliptest.lua: all passed" or "cliptest.lua: FAILED")
os.exit(ok and 0 or 1)
