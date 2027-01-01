-- radiotest.lua - boot self-test of internet radio (audio 1.2): audio.radio
-- and audio.resolve against radioserve, a pretend station on 127.0.0.1,
-- which runs this script and gives its port as the last argument:
--
--   radioserve /bin/lua /apps/tests/share/lua/radiotest.lua

local audio = require "audio"
local gfx = require "gfx"            -- only for gfx.clock
local ok = true
local port = tonumber(arg[#arg]) or 8017
local BASE = "http://127.0.0.1:" .. port

local function check(cond, what, got)
  print(("radiotest: %s %s (got %s)"):format(cond and "PASS" or "FAIL", what, tostring(got)))
  ok = ok and cond
end

local function wait(ms)              -- no sleep in Lua: spin on the clock
  local t = gfx.clock() + ms
  while gfx.clock() < t do end
end

check(tonumber(audio._VERSION) >= 1.2, "audio version 1.2 or later", audio._VERSION)

-- The server may still be starting.
local list, err
for _ = 1, 20 do
  list, err = audio.resolve(BASE .. "/list.m3u")
  if list then break end
  wait(250)
end
check(list and list[1] == BASE .. "/stream.mp3", "resolve: an M3U gives its stream", list and list[1] or err)
list, err = audio.resolve(BASE .. "/list.pls")
check(list and list[1] == BASE .. "/stream.ogg", "resolve: a PLS gives its stream", list and list[1] or err)

-- The reference: the same MP3 decoded from the file.
local d = assert(audio.load("/usr/share/sounds/test-523hz.mp3"))
local ref = {}
while true do
  local c = d:read(4096)
  if not c then break end
  ref[#ref + 1] = c
end
d:close()
ref = table.concat(ref)

-- Play a station: drive it as a player would, recording what we see.
local function listen(url, ms)
  local r = assert(audio.radio(url))
  local seen, titles, pcm = {}, {}, {}
  local last_state, msg
  local stop_at = gfx.clock() + ms
  while gfx.clock() < stop_at do
    local st, extra = r:state()
    if st ~= last_state then seen[#seen + 1] = st last_state = st end
    msg = extra
    local t = r:title()
    if t and titles[#titles] ~= t then titles[#titles + 1] = t end
    local c = r:read(4096)
    if c == nil then break end
    if #c > 0 then pcm[#pcm + 1] = c end
    wait(10)
  end
  local info, station = r:info(), r:station()
  local final, fmsg = r:state()
  r:close()
  return { seen = table.concat(seen, ","), titles = titles, pcm = table.concat(pcm),
           info = info, station = station, final = final, msg = fmsg or msg }
end

local m = listen(BASE .. "/stream.mp3", 15000)
check(m.seen:match("^connecting,buffering") and m.seen:match("playing") ~= nil,
      "an MP3 station: connecting, buffering, playing", m.seen)
check(m.info and m.info.format == "MP3" and m.info.rate == 44100, "its format", m.info and m.info.format)
check(m.station.name == "LeptOS Test FM" and m.station.genre == "Test" and m.station.bitrate == 128,
      "the station's name, genre, bitrate", m.station.name)
check(#m.titles >= 2 and m.titles[1] == "Song A" and m.titles[2] == "Song B",
      "the song titles from the ICY metadata change", table.concat(m.titles, ","))
check(#m.pcm >= 3 * #ref - 3 * 4608 and m.pcm:sub(1, #ref - 4608) == ref:sub(1, #ref - 4608),
      "the sound is the file's, three times over", ("%d of %d bytes"):format(#m.pcm, 3 * #ref))
check(m.final == "ended", "the server ending the stream ends it", m.final)

local icy = listen(BASE .. "/icy", 15000)
check(icy.final == "ended" and icy.station.name == "LeptOS Test FM" and #icy.pcm == #m.pcm,
      "a SHOUTcast server answering ICY 200 OK plays", icy.final .. " " .. tostring(icy.msg))
-- Five good connections that break: each time the retries begin anew.
local dr = listen(BASE .. "/drop", 30000)
check(dr.final == "error" and dr.msg and dr.msg:match("404"),
      "a station that drops out again and again goes on", dr.final .. " " .. tostring(dr.msg))

local o = listen(BASE .. "/stream.ogg", 15000)
check(o.info and o.info.format == "Ogg Vorbis" and #o.pcm > 44100 * 2, "an Ogg Vorbis station plays",
      o.info and o.info.format)

local e = listen(BASE .. "/nothing", 5000)
check(e.final == "error" and e.msg and e.msg:match("404"), "a 404 is an error", e.msg)
e = listen(BASE .. "/aac", 5000)
check(e.final == "error" and e.msg and e.msg:match("format not supported"), "an AAC station is refused", e.msg)
e = listen("http://127.0.0.1:" .. (port + 1) .. "/", 5000)
check(e.final == "error" and e.msg ~= nil, "a port nobody listens on is an error", e.msg)

-- Closing a station while it plays is quick (the threads stop).
local r = assert(audio.radio(BASE .. "/stream.mp3"))
wait(300)
local t0 = gfx.clock()
r:close()
check(gfx.clock() - t0 < 500, "closing a station that plays", ("%d ms"):format(math.floor(gfx.clock() - t0)))

print(ok and "radiotest: all passed" or "radiotest: FAILED")
os.exit(ok and 0 or 1)
