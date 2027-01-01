-- soundtest.lua - boot self-test of the Lua `audio` module (and a WAV for play);
-- then audio 1.1: the decoder reads that WAV back, and audio.levels; and
-- audio 1.3: audio.eq.
--
-- Like /sbin/audiotest it reads audiod's peak meter (the loudest mixed sample
-- since the last audio.info()) to see what the mixer computed.

local audio = require "audio"
local ok = true

local function check(cond, what, got)
  print(("soundtest: %s %s (got %s)"):format(cond and "PASS" or "FAIL", what, tostring(got)))
  ok = ok and cond
end

local info = assert(audio.info())
check(info.device ~= "", "a driver is attached", info.device)

-- audio.tone: a sine of amplitude 6000.
audio.info()                                  -- start a new peak measurement
audio.tone(660, 300, 6000)
local p = audio.info().peak
check(p >= 5900 and p <= 6000, "audio.tone peak ~6000", p)

-- s:write(table): a 500 Hz square wave of +-3000 at 8000 Hz.
local s = assert(audio.open(8000, 1, "soundtest"))
local t = {}
for i = 1, 800 do t[i] = (i % 16 < 8) and 3000 or -3000 end
s:write(t)
s:drain()
p = audio.info().peak
check(p == 3000, "table write, square wave peak 3000", p)

-- s:write(string) at stream volume 128.
s:volume(128)
s:write(string.pack("<" .. ("i2"):rep(#t), table.unpack(t)))
s:drain()
p = audio.info().peak
check(p == 1500, "string write at volume 128, peak 1500", p)
s:close()

-- A half-second 880 Hz stereo WAV for play (/apps/play, the next line of launch.list).
local rate, n = 22050, 22050 // 2
local frames = {}
for i = 0, n - 1 do
  local v = math.floor(5000 * math.sin(2 * math.pi * 880 * i / rate))
  frames[#frames + 1] = string.pack("<i2i2", v, v)
end
local data = table.concat(frames)
local f = assert(io.open("/tmp/chime.wav", "wb"))
f:write("RIFF", string.pack("<I4", 36 + #data), "WAVE",
        "fmt ", string.pack("<I4I2I2I4I4I2I2", 16, 1, 2, rate, rate * 4, 4, 16),
        "data", string.pack("<I4", #data), data)
f:close()

-- audio 1.1: that WAV back through the decoder (libaudiodec).
check(tonumber(audio._VERSION) >= 1.1, "audio version 1.1 or later", audio._VERSION)
local d = assert(audio.load("/tmp/chime.wav"))
local inf = d:info()
check(inf.format == "WAV" and inf.rate == rate and inf.channels == 2 and inf.frames == n,
      "audio.load: format, rate, channels, frames", ("%s %d %d %d"):format(inf.format, inf.rate, inf.channels, inf.frames))
check(math.abs(inf.seconds - 0.5) < 0.001, "d:info().seconds", inf.seconds)
local parts = {}
while true do
  local c = d:read(4000)
  if not c then break end
  parts[#parts + 1] = c
end
check(table.concat(parts) == data, "d:read gives back the samples written", #table.concat(parts))
check(d:seek(0.25) and math.abs(d:tell() - 0.25) < 0.001, "d:seek(0.25), d:tell()", d:tell())
local at = (n // 2) * 4
check(d:read(10) == data:sub(at + 1, at + 40), "d:read after the seek", "10 frames")
check(math.abs(d:length() - 0.5) < 0.001, "d:length()", d:length())
d:close()
local none, why = audio.load("/etc/os-release")
check(none == nil and type(why) == "string", "audio.load refuses a file that is not sound", why)

-- audio.levels: the peak of each channel, and the spectrum band of a sine.
local peaks, bars = audio.levels(data, 2, 16)
check(#peaks == 2 and math.abs(peaks[1] - 5000 / 32767) < 0.01, "levels: the peaks", peaks[1])
local function loudest(b)
  local k = 1
  for i = 2, #b do if b[i] > b[k] then k = i end end
  return k
end
local low = loudest(bars)
check(bars[low] > 0.6, "levels: the sine's band is loud (-16 dB)", ("%.2f"):format(bars[low]))
local hi = {}
for i = 0, 2047 do hi[#hi + 1] = string.pack("<i2", math.floor(5000 * math.sin(2 * math.pi * 3520 * i / rate))) end
local _, bars2 = audio.levels(table.concat(hi), 1, 16)
check(loudest(bars2) > low, "levels: a sine two octaves up lands in a higher band",
      ("%d > %d"):format(loudest(bars2), low))
local _, quiet = audio.levels(string.rep("\0\0", 2048), 1, 16)
check(quiet[loudest(quiet)] == 0, "levels: silence is all 0", quiet[1])

-- audio 1.3: audio.eq, the equalizer.
local function sine(freq, amp, frames, rate, ch)
  local t = {}
  for i = 0, frames - 1 do
    local v = math.floor(amp * math.sin(2 * math.pi * freq * i / rate) + 0.5)
    for _ = 1, ch do t[#t + 1] = v end
  end
  return string.pack("<" .. ("i2"):rep(#t), table.unpack(t))
end
-- The RMS of the second half of channel 1 (the filter has settled by then),
-- and the loudest sample anywhere.
local function rms(pcm, ch)
  local n = #pcm // (2 * ch)
  local sum, count, peak = 0, 0, 0
  for i = 0, n - 1 do
    local v = string.unpack("<i2", pcm, 1 + 2 * ch * i)
    if math.abs(v) > peak then peak = math.abs(v) end
    if i >= n // 2 then sum, count = sum + v * v, count + 1 end
  end
  return math.sqrt(sum / count), peak
end
local function ratio(e, freq, amp, rate, ch)
  local x = sine(freq, amp, 8192, rate, ch)
  e:reset()
  return rms(e:process(x), ch) / rms(x, ch)
end
local function gains(band, db)
  local g = { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 }
  if band then g[band] = db end
  return g
end

local e = audio.eq(44100, 2)
check(#e:bands() == 10 and e:bands()[1] == 31 and e:bands()[10] == 16000, "eq: 10 bands, 31 Hz to 16 kHz",
      #e:bands())
local tone = sine(1000, 5000, 4096, 44100, 2)
check(e:process(tone) == tone, "eq: flat leaves the sound as it is", #tone)
e:set(gains(6, 12))
local up = ratio(e, 1000, 3000, 44100, 2)
check(up > 3.7 and up < 4.3, "eq: +12 dB at 1 kHz makes a 1 kHz tone 4 times louder", ("%.2f"):format(up))
local low = ratio(e, 100, 3000, 44100, 2)
check(low > 0.95 and low < 1.1, "eq: ... and leaves 100 Hz alone", ("%.2f"):format(low))
local r = e:response({ 1000, 100 })
check(math.abs(r[1] - 12) < 0.3 and math.abs(r[2]) < 0.5, "eq: response says +12 dB at 1 kHz, 0 at 100 Hz",
      ("%.2f %.2f"):format(r[1], r[2]))
e:set(gains(6, -12))
local down = ratio(e, 1000, 3000, 44100, 2)
check(down > 0.22 and down < 0.28, "eq: -12 dB makes it 4 times quieter", ("%.3f"):format(down))
-- A shelf gives half its boost (in dB) at its corner, all of it well past.
e:set(gains(1, 12))
local corner = ratio(e, 31, 3000, 44100, 2)
local deep = e:response({ 10 })[1]
check(corner > 1.85 and corner < 2.15 and deep > 11.4, "eq: the low shelf: +6 dB at 31 Hz, +12 well below",
      ("%.2f %.1f dB"):format(corner, deep))
e:set(gains(10, 12))
local treble = ratio(e, 19000, 3000, 44100, 2)
check(treble > 3.4 and treble < 3.9, "eq: the high shelf lifts 19 kHz about 3.6 times", ("%.2f"):format(treble))
e:set(gains(), -6)
local pre = ratio(e, 1000, 3000, 44100, 2)
check(math.abs(pre - 0.5) < 0.02, "eq: preamp -6 dB halves it", ("%.3f"):format(pre))
e:set(gains(6, 12))
local _, peak = rms(e:process(sine(1000, 20000, 4096, 44100, 2)), 2)
check(peak == 32767 or peak == 32768, "eq: too loud holds at full scale (no wrap-around)", peak)
local m = audio.eq(22050, 1)
m:set(gains(10, 12))
local mono = ratio(m, 1000, 3000, 22050, 1)
check(mono > 0.95 and mono < 1.05, "eq: mono at 22050 Hz, the 16 kHz band left out", ("%.2f"):format(mono))
local h = audio.eq(48000, 2)
h:set(gains(6, 12))
local at48 = ratio(h, 1000, 3000, 48000, 2)
check(at48 > 3.7 and at48 < 4.3, "eq: the same at 48 kHz", ("%.2f"):format(at48))
local a, b = audio.eq(44100, 1), audio.eq(44100, 1)
a:set(gains(3, 6)) b:set(gains(3, 6))
local x = sine(125, 4000, 2048, 44100, 1)
a:process(x) a:reset()
check(a:process(x) == b:process(x), "eq: after reset, as good as new", #x)

print(ok and "soundtest: all passed" or "soundtest: FAILED")
os.exit(ok and 0 or 1)
