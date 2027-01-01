-- jukebox.lua - LeptOS's music player, written in Lua.
--
-- Two windows: the player (this file's first half: what is playing, the
-- time, a seek bar, a spectrum or level meter, the buttons, the volume) and
-- the playlist (A3). One loop serves both: gfx.wait (gfx 1.5) gives the
-- next event of either, with e.window.
--
-- The sound: libaudiodec decodes the file (audio.load, audio 1.1) and the
-- loop keeps an audiod stream topped up between events, never waiting in
-- write (s:space() says how much fits). The stream is named "jukebox", so
-- the volume mixer gives it a slider of its own.
--
--   lua jukebox.lua                      the last playlist back
--   lua jukebox.lua file ...             ... with these added; play the first
--   lua jukebox.lua list.m3u             that playlist instead; play it
--   lua jukebox.lua --test file ...      the boot's self-test (no user)
--   lua jukebox.lua --radio-test port    ... of the radio, against the
--                                        pretend station radioserve runs
--
-- Internet radio (audio 1.2): the playlist window's Radio tab lists the
-- stations, built-in (stations.m3u beside this file) and the user's own.
-- A station plays through audio.radio, which never waits: the loop reads
-- what has come, as it does from a file. A station cannot be paused: Pause
-- stops it, Play connects again, live.
--
-- Per user, in ~/.config/jukebox/: settings (volume, shuffle, repeat,
-- the view, whether the playlist is shown, the track, the station) and
-- last.m3u, the playlist, both written when the player closes; and
-- stations.m3u, the user's own stations, written when one is added.
--
-- Keys: Space play/pause, S stop, N next, P previous, Left/Right seek 5 s,
-- Up/Down volume, R repeat (off, all, one), U shuffle, L the playlist,
-- E the equalizer; in the playlist, Tab switches between the files and the
-- radio.
--
-- The equalizer (audio 1.3, audio.eq): 10 bands and a preamp, in a window
-- of its own. Every chunk goes through it on its way to the stream (feed),
-- files and stations alike, so the spectrum shows what is heard. What is
-- already in the stream's ring is not filtered again: while the window is
-- open, the ring is kept only about EQ_AHEAD seconds full, so a slider
-- moved is heard soon.

local gfx = require "gfx"
local audio = require "audio"
local sys = require "sys"
local _, ngettext = sys.gettext("jukebox")

local APP = "jukebox"
local SEEK_STEP = 5               -- seconds, Left and Right
local VOL_STEP = 16               -- of 256, Up and Down
local FRAME_MS = 40               -- redraw 25 times a second
local CHUNK = 2048                -- frames per write
local DIR = ((arg and arg[0]) or ""):match("^(.*)/") or "."
local config_dir = ((sys.home() or "/tmp"):gsub("/+$", "")) .. "/.config/jukebox"

-- ---------------------------------------------------------------------------
-- The playlist and the play state
-- ---------------------------------------------------------------------------
local tracks = {}                 -- { path =, title =, seconds = (nil: not known) }
local cur = 0                     -- the track playing or paused, 0 none
local state = "stopped"           -- "playing", "paused", "stopped"
local volume = 192                -- 0..256
local shuffle = false
local rep = "off"                 -- repeat: "off", "all", "one"
local order = {}                  -- the play order: track numbers
local message = nil               -- a problem to show in place of the title
local src = "file"                -- what Play plays: "file" (the tracks) or "radio"
local stations = {}               -- { name =, url =, own = (the user's), auto = (name not known) }
local st_cur = 0                  -- the station playing or chosen, 0 none

local function title_of(path)
    local name = path:match("([^/]+)$") or path
    return name:match("^(.*)%.[^.]+$") or name
end

-- A track; its length if the file says it at once (an MP3 does not: it
-- is learnt when the track plays).
local function add_track(path)
    local t = { path = path, title = title_of(path) }
    local d = audio.load(path)
    if d then
        local s = d:info().seconds
        if s > 0 then t.seconds = s end
        d:close()
    else
        t.bad = true
    end
    tracks[#tracks + 1] = t
end

local function make_order()
    order = {}
    for i = 1, #tracks do order[i] = i end
    if shuffle then
        for i = #order, 2, -1 do                    -- Fisher-Yates
            local j = math.random(i)
            order[i], order[j] = order[j], order[i]
        end
        for k, t in ipairs(order) do                 -- the current one first
            if t == cur then order[1], order[k] = order[k], order[1] break end
        end
    end
end

local function order_pos(t)
    for k, v in ipairs(order) do if v == t then return k end end
    return 0
end

-- The stations: an M3U of URLs, #EXTINF giving the name. A station of the
-- user's without a name is called by its host until it plays and says
-- its own (icy-name).
local function host_of(url)
    return url:match("^%a+://([^/:]+)") or url
end

local function read_stations(path, own)
    local f = io.open(path, "r")
    if not f then return end
    local name
    for raw in f:lines() do
        local line = raw:gsub("\r$", "")
        local t = line:match("^#EXTINF:%s*-?%d+%s*,(.*)$")
        if t then
            name = t
        elseif line:match("^https?://") then
            local auto = not name or name == ""
            stations[#stations + 1] = { name = auto and host_of(line) or name, url = line,
                                        own = own, auto = own and auto or nil }
            name = nil
        end
    end
    f:close()
end

local function load_stations()
    stations = {}
    read_stations(DIR .. "/stations.m3u", false)
    read_stations(config_dir .. "/stations.m3u", true)
end

local function make_config_dir()
    local parent = config_dir:match("^(.*)/")
    if parent then sys.mkdir(parent) end
    sys.mkdir(config_dir)
end

local function save_stations()
    make_config_dir()
    local f, err = io.open(config_dir .. "/stations.m3u", "w")
    if not f then return nil, err end
    f:write("#EXTM3U\n")
    for _, st in ipairs(stations) do
        if st.own then
            if not st.auto then f:write(("#EXTINF:-1,%s\n"):format(st.name)) end
            f:write(st.url, "\n")
        end
    end
    f:close()
    return true
end

-- ---------------------------------------------------------------------------
-- The sound: a decoder, and a stream kept topped up
-- ---------------------------------------------------------------------------
local dec, info                   -- the decoder of track `cur`, its info
local stream, cap                 -- the audiod stream, its ring in frames
local base = 0                    -- the decoder's frame when the stream opened
local written = 0                 -- frames written to the stream since
local ended = false               -- the decoder is done; the ring plays out
local recent = {}                 -- the writes still in the ring: { first =, data = }
local radio                       -- the station's audio.radio, while one plays

-- The equalizer's settings (the window, eqwin.lua, changes them), and the
-- stream's filter.
local EQ_AHEAD = 0.2              -- seconds in the ring while the EQ window is open
local eqs = { on = false,
              gains = { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 },  -- dB, -12..12, low to high
              pre = 0, auto = true,                       -- the preamp in dB; Auto: minus the largest boost
              preset = "Flat",                            -- the preset's name, "" once changed
              shown = false }                             -- the window is open: keep the ring short
local eq                          -- the stream's audio.eq, while a stream is open

-- The preamp in effect: Auto takes the largest boost off, so a boost can
-- never push the sound past full scale.
local function eq_preamp()
    if not eqs.auto then return eqs.pre end
    local top = 0
    for _, g in ipairs(eqs.gains) do top = math.max(top, g) end
    return -top
end

-- The settings into the stream's filter (all flat when the EQ is off).
local function eq_apply()
    if not eq then return end
    if eqs.on then eq:set(eqs.gains, eq_preamp()) else eq:set({}, 0) end
end

local function close_stream()
    if stream then stream:close() end
    stream, recent, eq = nil, {}, nil
end

local function close_track()
    close_stream()
    if dec then dec:close() end
    if radio then radio:close() end
    dec, info, ended, radio = nil, nil, false, nil
end

-- Where the listener is, in frames of the track: what was written less
-- what still waits in the ring.
local function heard_frames()
    if not stream then return dec and math.floor(dec:tell() * info.rate + 0.5) or 0 end
    return base + written - (cap - stream:space())
end

local function elapsed()
    return info and heard_frames() / info.rate or 0
end

local function open_stream()
    local s, err = audio.open(info.rate, info.channels, APP)
    if not s then message = err return false end
    stream = s
    stream:volume(volume)
    cap = stream:space()
    local ok, e = pcall(audio.eq, info.rate, info.channels)  -- a new filter: no old samples
    eq = ok and e or nil
    eq_apply()
    base = dec and math.floor(dec:tell() * info.rate + 0.5) or 0
    written, recent, ended = 0, {}, false
    return true
end

-- Open track t's decoder. An MP3 does not say its length: it is decoded
-- once to learn it (a moment), before the sound starts.
local function load_track(t)
    close_track()
    cur = t
    local d, err = audio.load(tracks[t].path)
    if not d then
        message = err
        tracks[t].bad = true
        return false
    end
    dec, info, message = d, d:info(), nil
    tracks[t].bad = nil
    tracks[t].seconds = info.seconds > 0 and info.seconds or dec:length()
    return true
end

local next_track                  -- (below)
local as_utf8                     -- (below)

-- Station st_cur, connecting from now; the stream opens once the first
-- sound says its rate (pump).
local function radio_play()
    close_track()
    local st = stations[st_cur]
    if not st then state = "stopped" return end
    local r, err = audio.radio(st.url)
    if not r then message = err state = "stopped" return end
    radio, message, state = r, nil, "playing"
end

local function play_station(i)
    src, st_cur = "radio", i
    radio_play()
end

local function play()
    if src == "radio" then
        if st_cur == 0 then st_cur = 1 end
        if state ~= "playing" then radio_play() end
        return
    end
    if #tracks == 0 then return end
    if state == "playing" then return end
    if cur == 0 or not dec then
        if cur == 0 then cur = order[1] or 1 end
        if not load_track(cur) then next_track(true) return end
    end
    if open_stream() then state = "playing" end
end

-- Pause: the ring is dropped (closing the stream), so the sound stops at
-- once; the decoder goes back to what was heard.
local function pause()
    if state ~= "playing" then return end
    if src == "radio" then close_track() state = "paused" return end   -- live: it stops
    local at = heard_frames()
    close_stream()
    dec:seek(at / info.rate)
    state = "paused"
end

local function stop()
    if src == "radio" then close_track() state = "stopped" return end
    close_stream()
    if dec then dec:seek(0) end
    state = "stopped"
end

local function play_pause()
    if state == "playing" then pause() else play() end
end

local function seek(sec)
    if not dec then return end
    local len = tracks[cur].seconds or 0
    sec = math.max(0, math.min(sec, len > 0 and len - 0.05 or sec))
    local was = state == "playing"
    close_stream()
    dec:seek(sec)
    if was then open_stream() end
end

local function set_volume(v)
    volume = math.max(0, math.min(256, math.floor(v + 0.5)))
    if stream then stream:volume(volume) end
end

-- Play track t from its start, keeping the state (playing or not).
local function go_to(t, start)
    local was = state == "playing" or start
    close_track()
    src = "file"
    state = "stopped"
    cur = t
    if was then play() end
end

-- The next track by the order. auto: the last one ended by itself (repeat
-- one plays it again; repeat off stops after the last).
-- The next station or the one before (d = 1, -1), playing if one played.
local function step_station(d)
    if #stations == 0 then return end
    st_cur = (math.max(st_cur, 1) - 1 + d) % #stations + 1
    if state == "playing" then radio_play() else close_track() state = "stopped" end
end

function next_track(auto)
    if src == "radio" then step_station(1) return end
    if #tracks == 0 then close_track() state = "stopped" cur = 0 return end
    if auto and rep == "one" and dec and not tracks[cur].bad then
        go_to(cur, true)
        return
    end
    local k = order_pos(cur) + 1
    if k > #order then
        if auto and rep == "off" then
            close_track()
            state = "stopped"
            return
        end
        if shuffle then cur = 0 make_order() end
        k = 1
    end
    -- Every track failing to open must not loop for ever.
    local bad = 0
    for _, tr in ipairs(tracks) do if tr.bad then bad = bad + 1 end end
    if bad >= #tracks then close_track() state = "stopped" return end
    go_to(order[k], auto)
end

local function prev_track()
    if src == "radio" then step_station(-1) return end
    if #tracks == 0 then return end
    if elapsed() > 3 then seek(0) return end        -- first back to the start
    local k = order_pos(cur) - 1
    if k < 1 then k = #order end
    go_to(order[k])
end

-- Into the stream, remembered for the spectrum. Returns the frames.
local function feed(c)
    local frames = #c // (2 * info.channels)
    if eq then c = eq:process(c) end
    stream:write(c)
    recent[#recent + 1] = { first = written, data = c }
    written = written + frames
    -- Keep what is still in the ring, and the 1024 frames before it:
    -- what is heard lags what was written by up to a ring.
    while recent[2] and recent[2].first <= written - cap - 1024 do
        table.remove(recent, 1)
    end
    return frames
end

-- How much to write now: what fits, but with the EQ window open no more
-- than EQ_AHEAD seconds ahead of what is heard.
local function room_now()
    local room = stream:space()
    if eqs.shown then
        local ahead = cap - room
        room = math.max(0, math.min(room, math.floor(EQ_AHEAD * info.rate) - ahead))
    end
    return room
end

-- A station: what has come, never waiting. An error or the end stops it.
local function pump_radio()
    local st, extra = radio:state()
    if st == "error" or st == "ended" then
        close_track()
        state = "stopped"
        message = st == "error" and extra or _("The station ended the stream")
        return
    end
    local s = stations[st_cur]
    if s and s.auto then                            -- its own name, once it says it
        local name = radio:station().name
        if name and name ~= "" then s.name, s.auto = as_utf8(name), nil save_stations() end
    end
    if not stream then
        info = radio:info()
        if not info then return end
        if not open_stream() then close_track() state = "stopped" return end
    end
    local room = room_now()
    while room > 0 do
        local c = radio:read(math.min(room, CHUNK))
        if not c or #c == 0 then break end
        room = room - feed(c)
    end
end

-- Keep the ring full; at the end of the track, once the ring has played
-- out, the next one.
local function pump()
    if state ~= "playing" then return end
    if radio then pump_radio() return end
    if not stream then return end
    local room = room_now()
    while room > 0 and not ended do
        local c = dec:read(math.min(room, CHUNK))
        if not c then ended = true break end
        room = room - feed(c)
    end
    if ended and stream:space() >= cap then next_track(true) end
end

-- The 1024 frames just heard, from the recent writes, for audio.levels.
local function heard_samples()
    if not stream or #recent == 0 then return nil end
    local bpf = 2 * info.channels
    local h = written - (cap - stream:space())      -- in the stream's frames
    local from, parts = h - 1024, {}
    for _, r in ipairs(recent) do
        local n = #r.data // bpf
        local a, b = math.max(from, r.first), math.min(h, r.first + n)
        if b > a then parts[#parts + 1] = r.data:sub((a - r.first) * bpf + 1, (b - r.first) * bpf) end
    end
    return #parts > 0 and table.concat(parts) or nil
end

-- ---------------------------------------------------------------------------
-- The player window
-- ---------------------------------------------------------------------------
local th = gfx.theme()
local win, scale, lh              -- the window, its text scale, line height
local W, H, PAD = 0, 0, 8
local lay = {}                    -- the layout: rectangles by name
local viz = "spectrum"            -- or "meter"
local BANDS = 16
local bars, peaks = {}, {}        -- what is shown: they fall back slowly
for i = 1, BANDS do bars[i] = 0 end
local bars_max = 0                -- the loudest bar drawn (the self-test looks)
local marquee, last_draw = 0, gfx.clock()
local drag = nil                  -- "seek" or "volume" while the button is held
local drag_pos = 0                -- the seek bar's position while dragging
local playlist_shown = false
local toggle_playlist             -- (the playlist window, below)
local toggle_eq                   -- (the EQ window, below)

local function layout()
    local bh = lh + 12                              -- a button
    W = math.max(360, lh * 24, 9 * (bh + 12) + 2 * PAD + lh)     -- 9 buttons in a row
    local y = PAD
    lay.title = { x = PAD, y = y, w = W - 2 * PAD, h = lh }
    y = y + lh + 6
    local tw = math.max(win:textwidth("00:00 / 00:00", scale), lh * 7)
    lay.viz = { x = PAD, y = y, w = W - 3 * PAD - tw, h = lh * 3 }
    lay.time = { x = W - PAD - tw, y = y, w = tw, h = lh * 3 }
    y = y + lay.viz.h + 8
    lay.seek = { x = PAD, y = y, w = W - 2 * PAD, h = lh }
    y = y + lh + 6
    local names = { "prev", "play", "pause", "stop", "next" }
    local x = PAD
    for _, n in ipairs(names) do
        lay[n] = { x = x, y = y, w = bh + 8, h = bh }
        x = x + bh + 8 + 4
    end
    x = W - PAD - bh - 8
    for _, n in ipairs({ "list", "eq", "repeat", "shuffle" }) do
        lay[n] = { x = x, y = y, w = bh + 8, h = bh }
        x = x - bh - 8 - 4
    end
    y = y + bh + 8
    local vt = win:textwidth(_("Volume"), scale)
    lay.vollabel = { x = PAD, y = y, w = vt, h = lh }
    local pct = win:textwidth("100%", scale)
    lay.volume = { x = PAD + vt + 8, y = y, w = W - 3 * PAD - vt - 8 - pct, h = lh }
    lay.volpct = { x = W - PAD - pct, y = y, w = pct, h = lh }
    H = y + lh + PAD
end

local function inside(r, x, y)
    return r and x >= r.x and x < r.x + r.w and y >= r.y and y < r.y + r.h
end

local function fmt_time(s)
    if not s or s ~= s then return "--:--" end
    s = math.floor(s)
    if s >= 3600 then return ("%d:%02d:%02d"):format(s // 3600, s // 60 % 60, s % 60) end
    return ("%d:%02d"):format(s // 60, s % 60)
end

-- Shapes for the button icons, from fills and trapezoids.
local function tri_right(x, y, w, h, c)
    win:trapezoid(x, y, 0, x + w / 2, y + h / 2, w / 2, c)
    win:trapezoid(x + w / 2, y + h / 2, w / 2, x, y + h, 0, c)
end
local function tri_left(x, y, w, h, c)
    win:trapezoid(x + w, y, 0, x + w / 2, y + h / 2, w / 2, c)
    win:trapezoid(x + w / 2, y + h / 2, w / 2, x + w, y + h, 0, c)
end
local function line(x1, y1, x2, y2, c)          -- 2 pixels wide, steep enough
    if y1 > y2 then x1, y1, x2, y2 = x2, y2, x1, y1 end
    win:trapezoid(x1, y1, 1, x2, y2, 1, c)
end
local function frame(r, c, t, w)                -- in window w (the player's)
    w = w or win
    w:fill(r.x, r.y, r.w, t, c)
    w:fill(r.x, r.y + r.h - t, r.w, t, c)
    w:fill(r.x, r.y, t, r.h, c)
    w:fill(r.x + r.w - t, r.y, t, r.h, c)
end

local function icon(name, r, c)
    local s = math.floor(r.h * 0.45)
    local x, y = r.x + (r.w - s) // 2, r.y + (r.h - s) // 2
    if name == "play" then
        tri_right(x + s // 8, y, s, s, c)
    elseif name == "pause" then
        win:fill(x + s // 8, y, s // 3, s, c)
        win:fill(x + s - s // 8 - s // 3, y, s // 3, s, c)
    elseif name == "stop" then
        win:fill(x, y, s, s, c)
    elseif name == "prev" then
        win:fill(x, y, math.max(2, s // 6), s, c)
        tri_left(x + s // 5, y, s - s // 5, s, c)
    elseif name == "next" then
        tri_right(x, y, s - s // 5, s, c)
        win:fill(x + s - math.max(2, s // 6), y, math.max(2, s // 6), s, c)
    elseif name == "shuffle" then
        local a = s // 4
        line(x, y + a, x + s - a, y + s - a, c)
        line(x, y + s - a, x + s - a, y + a, c)
        tri_right(x + s - a, y, a, 2 * a, c)
        tri_right(x + s - a, y + s - 2 * a, a, 2 * a, c)
    elseif name == "repeat" then
        local t = math.max(2, s // 8)
        local box = { x = x, y = y + s // 6, w = s, h = s - s // 3 }
        frame(box, c, t)
        win:fill(box.x + box.w // 3, box.y - t, box.w // 3, 3 * t, lay._bg)
        tri_right(box.x + box.w // 3, box.y - s // 6, s // 4, s // 3, c)
        if rep == "one" then
            local one = "1"
            win:text(r.x + r.w - win:textwidth(one, scale) - 3, r.y + r.h - lh - 1, one, c, scale)
        end
    elseif name == "eq" then                        -- three sliders
        local t = math.max(2, s // 8)
        local knob = { s // 5, s // 2, s // 3 }
        for k = 0, 2 do
            local xx = x + t + k * (s - 3 * t) // 2
            win:fill(xx, y, t, s, c)
            win:fill(xx - t, y + knob[k + 1], 3 * t, 2 * t, c)
        end
    elseif name == "list" then
        local t = math.max(2, s // 7)
        for k = 0, 2 do
            local yy = y + k * (s - t) // 2
            win:fill(x, yy, t, t, c)
            win:fill(x + 2 * t, yy, s - 2 * t, t, c)
        end
    end
end

local function button(name, active)
    local r = lay[name]
    local bg = active and th.default_button or th.button
    local fg = active and th.default_button_text or th.button_text
    win:fill(r.x, r.y, r.w, r.h, bg)
    if th.line > 0 then frame(r, th.outline, math.min(th.line, 2)) end
    lay._bg = bg
    icon(name, r, fg)
end

local function bar(r, frac, fill)
    local y, h = r.y + r.h // 2 - 3, 6
    win:fill(r.x, y, r.w, h, th.scroll_track)
    local fw = math.floor(r.w * math.max(0, math.min(1, frac)) + 0.5)
    win:fill(r.x, y, fw, h, fill)
    local k = math.max(4, lh // 2)                   -- the knob
    win:fill(math.min(r.x + fw - k // 2, r.x + r.w - k), r.y + (r.h - lh) // 2 + 2,
             k, lh - 4, th.scroll_thumb)
end

local function draw_viz(r)
    win:fill(r.x, r.y, r.w, r.h, th.field)
    local samples = state == "playing" and heard_samples() or nil
    local p, b = {}, {}
    if samples then p, b = audio.levels(samples, info.channels, BANDS) end
    for i = 1, BANDS do                             -- up at once, down slowly
        bars[i] = math.max(b[i] or 0, (bars[i] or 0) - 0.06)
        bars_max = math.max(bars_max, bars[i])
    end
    local nch = info and info.channels or 2
    for c = 1, math.max(2, nch) do
        local v = p[c] or 0
        v = v > 0 and math.max(0, (20 * math.log(v, 10) + 48) / 48) or 0     -- dB
        peaks[c] = math.max(v, (peaks[c] or 0) - 0.05)
    end
    if viz == "spectrum" then
        local gap = 2
        local bw = (r.w - 8 - gap * (BANDS - 1)) / BANDS
        for i = 1, BANDS do
            local bh = math.floor((r.h - 8) * bars[i] + 0.5)
            local x = r.x + 4 + math.floor((i - 1) * (bw + gap))
            if bh > 0 then win:fill(x, r.y + r.h - 4 - bh, math.max(1, math.floor(bw)), bh, th.accent) end
        end
    else
        local n = math.min(2, math.max(1, nch))
        local rowh = (r.h - 12) // n
        for c = 1, n do
            local v = peaks[c] or 0
            local y = r.y + 4 + (c - 1) * (rowh + 4)
            local full = r.w - 8
            local w1 = math.floor(full * v)
            local warn = math.floor(full * 0.85)
            win:fill(r.x + 4, y, math.min(w1, warn), rowh, th.accent)
            if w1 > warn then win:fill(r.x + 4 + warn, y, w1 - warn, rowh, th.error) end
        end
    end
end

local function draw()
    local now = gfx.clock()
    local dt = now - last_draw
    last_draw = now
    win:fill(0, 0, W, H, th.window)

    -- The title, scrolling when it does not fit. Text is not clipped, so the
    -- margins are painted over afterwards.
    local r = lay.title
    local t
    if message then t = message
    elseif src == "radio" and stations[st_cur] then
        t = stations[st_cur].name
        local song = radio and radio:title()
        if song and song ~= "" then t = t .. " - " .. song end
    elseif cur > 0 then t = ("%d. %s"):format(cur, tracks[cur].title)
    elseif #tracks == 0 then t = _("No tracks: add some in the playlist (L)")
    else t = _("Press play") end
    local tw = win:textwidth(t, scale)
    local tc = message and th.error or th.text
    if tw <= r.w then
        marquee = 0
        win:text(r.x, r.y, t, tc, scale)
    else
        local gap = lh * 3
        marquee = (marquee + dt * 0.03) % (tw + gap)
        local x = r.x - math.floor(marquee)
        win:text(x, r.y, t, tc, scale)
        win:text(x + tw + gap, r.y, t, tc, scale)
        win:fill(0, r.y, r.x, lh, th.window)
        win:fill(r.x + r.w, r.y, W - r.x - r.w, lh, th.window)
    end

    draw_viz(lay.viz)

    -- The time: elapsed / total, the state, the track's place. A station:
    -- LIVE, connecting or buffering, its place.
    r = lay.time
    local words = { playing = _("Playing"), paused = _("Paused"), stopped = _("Stopped") }
    if src == "radio" then
        local s1 = state == "playing" and _("LIVE") or "--:--"
        win:text(r.x + r.w - win:textwidth(s1, scale), r.y, s1, state == "playing" and th.accent or th.text, scale)
        local rs, pct = nil, nil
        if radio then rs, pct = radio:state() end
        local s2 = rs == "connecting" and _("Connecting...")
                or rs == "buffering" and _("Buffering %d%%"):format(pct or 0) or words[state]
        win:text(r.x + r.w - win:textwidth(s2, scale), r.y + lh, s2, th.text_dim, scale)
        local s3 = ("%d / %d"):format(st_cur, #stations)
        win:text(r.x + r.w - win:textwidth(s3, scale), r.y + 2 * lh, s3, th.text_dim, scale)
        local sk = lay.seek                         -- no seeking a station: the bar, dimmed
        win:fill(sk.x, sk.y + sk.h // 2 - 3, sk.w, 6, th.scroll_track)
    else
        local len = cur > 0 and tracks[cur].seconds or nil
        local pos = drag == "seek" and drag_pos * (len or 0) or elapsed()
        local s1 = fmt_time(pos) .. " / " .. fmt_time(len)
        win:text(r.x + r.w - win:textwidth(s1, scale), r.y, s1, th.text, scale)
        local s2 = words[state]
        win:text(r.x + r.w - win:textwidth(s2, scale), r.y + lh, s2, th.text_dim, scale)
        if #tracks > 0 then
            local s3 = ("%d / %d"):format(math.max(cur, 0), #tracks)
            win:text(r.x + r.w - win:textwidth(s3, scale), r.y + 2 * lh, s3, th.text_dim, scale)
        end

        bar(lay.seek, (len and len > 0) and pos / len or 0, th.accent)
    end

    button("prev"); button("play", state == "playing"); button("pause", state == "paused")
    button("stop"); button("next")
    button("shuffle", shuffle); button("repeat", rep ~= "off"); button("list", playlist_shown)
    button("eq", eqs.shown)

    win:text(lay.vollabel.x, lay.vollabel.y, _("Volume"), th.text, scale)
    bar(lay.volume, volume / 256, th.accent)
    local pct = ("%d%%"):format(math.floor(volume * 100 / 256 + 0.5))
    win:text(lay.volpct.x + lay.volpct.w - win:textwidth(pct, scale), lay.volpct.y, pct, th.text, scale)
    win:show()
end

local function frac_in(r, x)
    return math.max(0, math.min(1, (x - r.x) / r.w))
end

local function cycle_repeat()
    rep = rep == "off" and "all" or rep == "all" and "one" or "off"
end

local function set_shuffle(on)
    shuffle = on
    make_order()
end

local function on_click(x, y)
    if inside(lay.prev, x, y) then prev_track()
    elseif inside(lay.play, x, y) then play()
    elseif inside(lay.pause, x, y) then if state == "paused" then play() else pause() end
    elseif inside(lay.stop, x, y) then stop()
    elseif inside(lay.next, x, y) then next_track(false)
    elseif inside(lay.shuffle, x, y) then set_shuffle(not shuffle)
    elseif inside(lay["repeat"], x, y) then cycle_repeat()
    elseif inside(lay.list, x, y) then toggle_playlist()
    elseif inside(lay.eq, x, y) then toggle_eq()
    elseif inside(lay.viz, x, y) then viz = viz == "spectrum" and "meter" or "spectrum"
    elseif inside(lay.seek, x, y) and dec then drag, drag_pos = "seek", frac_in(lay.seek, x)
    elseif inside(lay.volume, x, y) then drag = "volume" set_volume(256 * frac_in(lay.volume, x))
    end
end

local function on_player_event(e)
    if e.type == "mouse" then
        if e.kind == "press" and e.left then
            on_click(e.x, e.y)
        elseif e.kind == "move" and drag then
            if drag == "seek" then drag_pos = frac_in(lay.seek, e.x)
            else set_volume(256 * frac_in(lay.volume, e.x)) end
        elseif e.kind == "release" and drag then
            if drag == "seek" then seek(drag_pos * (tracks[cur].seconds or 0)) end
            drag = nil
        end
    elseif e.type == "key" and e.pressed then
        local c = e.char and e.char:lower()
        local sc = e.scancode
        if e.extended and sc == 0x4b then seek(elapsed() - SEEK_STEP)
        elseif e.extended and sc == 0x4d then seek(elapsed() + SEEK_STEP)
        elseif e.extended and sc == 0x48 then set_volume(volume + VOL_STEP)
        elseif e.extended and sc == 0x50 then set_volume(volume - VOL_STEP)
        elseif sc == 0x39 then play_pause()
        elseif c == "s" then stop()
        elseif c == "n" then next_track(false)
        elseif c == "p" then prev_track()
        elseif c == "r" then cycle_repeat()
        elseif c == "u" then set_shuffle(not shuffle)
        elseif c == "l" then toggle_playlist()
        elseif c == "e" then toggle_eq()
        end
    end
end

-- ---------------------------------------------------------------------------
-- The playlist window
-- ---------------------------------------------------------------------------
local AUDIO_EXT = { mp3 = true, flac = true, ogg = true, oga = true, wav = true }
local AUDIO_FILTER = ".mp3,.flac,.ogg,.oga,.wav"

local pl = nil                    -- the window while it is shown
local pscale, plh = 2, 16         -- its text scale, line height
local PW, PH = 360, 320           -- its size (kept while it is hidden)
local PX, PY                      -- where it opens: below the player
local play_lay = {}               -- its layout
local sel, anchor, cursor, top = {}, 0, 0, 0     -- selection; top: rows scrolled
local pl_dirty, drawn_cur, drawn_state, drawn_st = true, -1, "", -1
local tab = "files"               -- the tab shown: "files" or "radio"
local views = { files = {}, radio = {} }         -- the other tab's selection and scroll
local BUTTONS = { files = { "add", "folder", "remove", "clear", "open", "save" },
                  radio = { "station", "unstation", "tune" } }
local mods = { shift = false, ctrl = false }     -- mouse events carry none
local last_click = { t = 0, row = 0 }
local sb_grab = nil               -- where on the thumb it was taken, dragging
local last_dir = sys.home() or "/"

local function nrows()
    return tab == "radio" and #stations or #tracks
end

local function is_audio(name)
    local ext = name:match("%.([^./]+)$")
    return ext and AUDIO_EXT[ext:lower()] or false
end

-- After the list changed: find the track that plays in its new place (or
-- stop, if it went), a new order, a redraw.
local function edited(playing)
    cur = 0
    for i, t in ipairs(tracks) do if t == playing then cur = i end end
    if cur == 0 and playing then close_track() state = "stopped" end
    make_order()
    pl_dirty = true
end

local function add_paths(paths)
    local playing = tracks[cur]
    for _, p in ipairs(paths) do add_track(p) end
    edited(playing)
end

-- Every sound file in a folder (not its subfolders), sorted by name.
local function add_folder(dir)
    local list = sys.dir(dir)
    if not list then return 0 end
    local paths = {}
    for _, f in ipairs(list) do
        if not f.dir and is_audio(f.name) then paths[#paths + 1] = dir:gsub("/$", "") .. "/" .. f.name end
    end
    add_paths(paths)
    return #paths
end

local function remove_selected()
    local playing, keep = tracks[cur], {}
    for i, t in ipairs(tracks) do if not sel[i] then keep[#keep + 1] = t end end
    tracks = keep
    cursor = math.min(math.max(cursor, 1), #tracks)
    sel = {}
    if cursor > 0 then sel[cursor], anchor = true, cursor end
    edited(playing)
end

local function clear_list()
    close_track()
    tracks, sel, cursor, anchor, top, cur, state = {}, {}, 0, 0, 0, 0, "stopped"
    edited(nil)
end

-- The selected tracks one place up (d = -1) or down (1).
local function move_selected(d)
    local n = #tracks
    if n == 0 or (d < 0 and sel[1]) or (d > 0 and sel[n]) then return end
    local playing = tracks[cur]
    local a, b, step = 1, n, 1
    if d > 0 then a, b, step = n, 1, -1 end
    for i = a, b, step do
        if sel[i] then
            local j = i + d
            tracks[i], tracks[j] = tracks[j], tracks[i]
            sel[i], sel[j] = sel[j], sel[i]
        end
    end
    cursor = math.max(1, math.min(n, cursor + d))
    edited(playing)
end

-- A length in whole seconds; nil: not known, or nonsense from a file (more
-- than 1000 hours, no number).
local function whole_seconds(s)
    return s and s > 0 and s < 3600000 and math.floor(s + 0.5) or nil
end

-- M3U: #EXTM3U, then #EXTINF:<seconds>,<title> and the path of each track.
-- A relative path is read relative to the playlist's folder.
local function save_m3u(path)
    if not path:lower():match("%.m3u8?$") then path = path .. ".m3u" end
    local f, err = io.open(path .. ".new", "w")          -- the old one stays until this is whole
    if not f then return nil, err end
    local ok = f:write("#EXTM3U\n")
    for _, t in ipairs(tracks) do
        ok, err = f:write(("#EXTINF:%d,%s\n%s\n"):format(whole_seconds(t.seconds) or -1,
                                                        (t.title:gsub("[\r\n]", " ")), t.path))
        if not ok then break end
    end
    local closed, cerr = f:close()
    if ok and closed then ok, err = os.rename(path .. ".new", path) else ok, err = nil, err or cerr end
    if not ok then os.remove(path .. ".new") return nil, err end
    return path
end

local function load_m3u(path, append)
    local f, err = io.open(path, "r")
    if not f then return nil, err end
    local dir = path:match("^(.*)/") or "."
    local playing = tracks[cur]
    if not append then
        close_track()
        tracks, sel, cursor, anchor, top, cur, state, playing = {}, {}, 0, 0, 0, 0, "stopped", nil
    end
    local secs, title = nil, nil
    for raw in f:lines() do
        local line = raw:gsub("\r$", "")
        local s, t = line:match("^#EXTINF:%s*(-?%d+)%s*,(.*)$")
        if s then
            secs, title = tonumber(s), t
        elseif line ~= "" and not line:match("^#") then
            local p = line:match("^/") and line or dir .. "/" .. line
            tracks[#tracks + 1] = { path = p, title = (title and title ~= "") and title or title_of(p),
                                    seconds = whole_seconds(secs) }
            secs, title = nil, nil
        end
    end
    f:close()
    edited(playing)
    return #tracks
end

-- A station of the user's: a stream's URL, or a playlist link (.m3u, .pls)
-- resolved to its first stream. Its name comes when it first plays.
local function add_station(url)
    url = url:gsub("^%s+", ""):gsub("%s+$", "")
    if not url:match("^https?://") then
        return nil, _("A station's address starts with http:// or https://")
    end
    local list, err = audio.resolve(url)
    if not list then return nil, err end
    stations[#stations + 1] = { name = host_of(list[1]), url = list[1], own = true, auto = true }
    local ok, werr = save_stations()
    if not ok then return nil, werr end
    return #stations
end

-- The selected stations that are the user's; the one playing stops.
-- Returns how many went, and whether a built-in one was asked to.
local function remove_stations()
    local keep, gone, builtin = {}, 0, false
    local playing = stations[st_cur]
    for i, st in ipairs(stations) do
        if sel[i] and st.own then gone = gone + 1
        else
            keep[#keep + 1] = st
            if sel[i] then builtin = true end
        end
    end
    if gone == 0 then return 0, builtin end
    stations = keep
    st_cur = 0
    for i, st in ipairs(stations) do if st == playing then st_cur = i end end
    if st_cur == 0 and src == "radio" then close_track() state = "stopped" end
    cursor = math.min(math.max(cursor, 1), #stations)
    sel = {}
    if cursor > 0 then sel[cursor], anchor = true, cursor end
    save_stations()
    return gone, builtin
end

local function pl_layout()
    local L = play_lay
    L.rowh = plh + 4
    local names = BUTTONS[tab]
    L.names = names
    L.labels = { add = _("Add files"), folder = _("Add folder"), remove = _("Remove"),
                 clear = _("Clear"), open = _("Open..."), save = _("Save..."),
                 station = _("Add station..."), unstation = _("Remove"), tune = _("Play") }
    -- The tabs, along the top.
    L.tabh = plh + 8
    local x = PAD
    for _k, t in ipairs({ "files", "radio" }) do       -- (not `_`: that is gettext)
        local label = t == "files" and _("Files") or _("Radio")
        local w = pl:textwidth(label, pscale) + 24
        L["tab_" .. t] = { x = x, y = PAD, w = w, h = L.tabh, label = label }
        x = x + w + 2
    end
    -- The buttons, in as many rows as the width needs.
    local bh, gap = plh + 10, 6
    local rows, x, row = {}, PAD, 1
    for _, n in ipairs(names) do
        local bw = pl:textwidth(L.labels[n], pscale) + 16
        if x + bw > PW - PAD and x > PAD then row, x = row + 1, PAD end
        rows[n] = { row = row, x = x, w = bw }
        x = x + bw + gap
    end
    local by = PH - PAD - row * (bh + gap) + gap
    for _, n in ipairs(names) do
        local r = rows[n]
        L[n] = { x = r.x, y = by + (r.row - 1) * (bh + gap), w = r.w, h = bh }
    end
    L.status = { x = PAD, y = by - plh - 6, w = PW - 2 * PAD, h = plh }
    local SB = math.max(10, plh * 3 // 4)
    local ly = PAD + L.tabh
    L.list = { x = PAD, y = ly, w = PW - 2 * PAD - SB - 2, h = math.max(L.rowh, L.status.y - 6 - ly) }
    L.sb = { x = PW - PAD - SB, y = ly, w = SB, h = L.list.h }
    L.visible = math.max(1, L.list.h // L.rowh)
    L.numw = pl:textwidth("0000.", pscale)
    L.lenw = pl:textwidth("00:00:00", pscale)
end

local function clamp_top()
    top = math.max(0, math.min(top, nrows() - play_lay.visible))
end

-- The files or the radio: each keeps its own selection and scroll.
local function switch_tab(t)
    if t == tab then return end
    views[tab] = { sel = sel, anchor = anchor, cursor = cursor, top = top }
    tab = t
    local v = views[t]
    sel, anchor, cursor, top = v.sel or {}, v.anchor or 0, v.cursor or 0, v.top or 0
    if pl then pl_layout() clamp_top() end
    pl_dirty = true
end

local function show_cursor()
    if cursor < 1 then return end
    if cursor - 1 < top then top = cursor - 1 end
    if cursor > top + play_lay.visible then top = cursor - play_lay.visible end
    clamp_top()
end

-- s, or if it is not UTF-8 (an old file's or station's name) as Latin-1.
function as_utf8(s)
    if utf8.len(s) then return s end
    return (s:gsub("[\x80-\xFF]", function(c) return utf8.char(c:byte()) end))
end

-- s cut to fit maxw pixels, with "..." when cut.
local function fit(w, s, maxw, sc)
    if w:textwidth(s, sc) <= maxw then return s end
    s = as_utf8(s)
    local n = utf8.len(s)
    local function cut(k) return s:sub(1, (utf8.offset(s, k + 1) or #s + 1) - 1) .. "..." end
    local lo, hi = 0, n
    while lo < hi do
        local mid = (lo + hi + 1) // 2
        if w:textwidth(cut(mid), sc) <= maxw then lo = mid else hi = mid - 1 end
    end
    return cut(lo)
end

local function thumb()
    local L, n = play_lay, nrows()
    if n <= L.visible then return nil end
    local h = math.max(plh, L.sb.h * L.visible // n)
    local y = L.sb.y + math.floor((L.sb.h - h) * top / (n - L.visible) + 0.5)
    return y, h
end

local function pl_draw()
    local L = play_lay
    pl:fill(0, 0, PW, PH, th.window)
    local r = L.list
    for _, t in ipairs({ "files", "radio" }) do     -- the tabs: the one shown joins the list
        local b = L["tab_" .. t]
        local on = t == tab
        pl:fill(b.x, b.y, b.w, b.h, on and th.field or th.button)
        if th.line > 0 and not on then frame(b, th.outline, 1, pl) end
        local label = th.uppercase and b.label:upper() or b.label
        pl:text(b.x + (b.w - pl:textwidth(label, pscale)) // 2, b.y + (b.h - plh) // 2, label,
                on and th.text or th.button_text, pscale)
    end
    pl:fill(r.x, r.y, r.w, r.h, th.field)
    local empty = tab == "radio" and _("No stations: add one") or _("Empty: add files or a folder")
    if nrows() == 0 then
        pl:text(r.x + 6, r.y + 4, fit(pl, empty, r.w - 12, pscale), th.text_dim, pscale)
    end
    for i = top + 1, math.min(#tracks, top + L.visible) do
        if tab == "radio" then break end
        local t = tracks[i]
        local y = r.y + (i - top - 1) * L.rowh
        local fg = th.text
        if sel[i] then
            pl:fill(r.x, y, r.w, L.rowh, th.selection)
            fg = th.selection_text
        elseif i == cur and src == "file" then
            fg = th.accent
        end
        if t.bad then fg = th.error end
        local num = ("%d."):format(i)
        local ty = y + 2
        pl:text(r.x + 4 + L.numw - pl:textwidth(num, pscale), ty, num, fg, pscale)
        local len = fmt_time(t.seconds)
        if not t.seconds then len = "" end
        pl:text(r.x + r.w - 4 - pl:textwidth(len, pscale), ty, len, fg, pscale)
        local tx = r.x + 4 + L.numw + 6
        local mark = (i == cur and src == "file") and (state == "playing" and "> " or "| ") or ""
        pl:text(tx, ty, fit(pl, mark .. t.title, r.x + r.w - 10 - L.lenw - tx, pscale), fg, pscale)
        if i == cursor then frame({ x = r.x, y = y, w = r.w, h = L.rowh }, th.focus, 1, pl) end
    end
    if tab == "radio" then                          -- the stations: the user's say so
        local yours = _("yours")
        local yw = pl:textwidth(yours, pscale)
        for i = top + 1, math.min(#stations, top + L.visible) do
            local st = stations[i]
            local y = r.y + (i - top - 1) * L.rowh
            local on = src == "radio" and i == st_cur
            local fg, dim = th.text, th.text_dim
            if sel[i] then
                pl:fill(r.x, y, r.w, L.rowh, th.selection)
                fg, dim = th.selection_text, th.selection_text
            elseif on then
                fg = th.accent
            end
            local num = ("%d."):format(i)
            local ty = y + 2
            pl:text(r.x + 4 + L.numw - pl:textwidth(num, pscale), ty, num, fg, pscale)
            local right = r.x + r.w - 4
            if st.own then
                pl:text(right - yw, ty, yours, dim, pscale)
                right = right - yw - 8
            end
            local tx = r.x + 4 + L.numw + 6
            local mark = on and (state == "playing" and "> " or "| ") or ""
            pl:text(tx, ty, fit(pl, mark .. st.name, right - tx, pscale), fg, pscale)
            if i == cursor then frame({ x = r.x, y = y, w = r.w, h = L.rowh }, th.focus, 1, pl) end
        end
    end
    -- The scroll bar.
    pl:fill(L.sb.x, L.sb.y, L.sb.w, L.sb.h, th.scroll_track)
    local ty, thh = thumb()
    if ty then pl:fill(L.sb.x + 1, ty, L.sb.w - 2, thh, th.scroll_thumb) end
    -- How many, how long.
    local total, known = 0, true
    for _, t in ipairs(tracks) do
        if t.seconds then total = total + t.seconds else known = false end
    end
    local st = ngettext("%d track", "%d tracks", #tracks):format(#tracks)
    if #tracks > 0 then st = st .. ", " .. fmt_time(total) .. (known and "" or "+") end
    if tab == "radio" then st = ngettext("%d station", "%d stations", #stations):format(#stations) end
    pl:text(L.status.x, L.status.y, st, th.text_dim, pscale)
    for _, n in ipairs(L.names) do
        local b = L[n]
        pl:fill(b.x, b.y, b.w, b.h, th.button)
        if th.line > 0 then frame(b, th.outline, math.min(th.line, 2), pl) end
        local label = th.uppercase and L.labels[n]:upper() or L.labels[n]
        pl:text(b.x + (b.w - pl:textwidth(label, pscale)) // 2, b.y + (b.h - plh) // 2, label,
                th.button_text, pscale)
    end
    pl:show()
    pl_dirty, drawn_cur, drawn_state, drawn_st = false, cur, state, src == "radio" and st_cur or 0
end

local function show_playlist()
    if pl then return end
    pl = gfx.open(PW, PH, _("Playlist"), { resizable = true, x = PX, y = PY })
    if not pl then return end
    pscale, plh = pl:uifont()
    PW, PH = pl:size()
    pl_layout()
    clamp_top()
    playlist_shown, pl_dirty = true, true
end

local function hide_playlist()
    if pl then pl:close() end
    pl, playlist_shown, sb_grab = nil, false, nil
end

toggle_playlist = function()
    if pl then hide_playlist() else show_playlist() end
end

-- The buttons with dialogs. The dialogs are modal: the sound stops while
-- one is open (nothing tops the ring up) and goes on after it.
local function do_button(n)
    if n == "add" then
        local p = gfx.openfile(AUDIO_FILTER, last_dir)
        if p then last_dir = p:match("^(.*)/") or last_dir add_paths({ p }) end
    elseif n == "folder" then
        local d = gfx.pickfolder(last_dir)
        if d then last_dir = d add_folder(d) end
    elseif n == "remove" then remove_selected()
    elseif n == "clear" then clear_list()
    elseif n == "open" then
        local p = gfx.openfile(".m3u,.m3u8", last_dir)
        if p then
            last_dir = p:match("^(.*)/") or last_dir
            local ok, err = load_m3u(p)
            if not ok then gfx.error(err) end
        end
    elseif n == "save" then
        local p = gfx.savefile(".m3u", last_dir .. "/" .. _("playlist") .. ".m3u")
        if p then
            local ok, err = save_m3u(p)
            if not ok then gfx.error(err) end
        end
    elseif n == "station" then
        local url = gfx.input(_("The station's address (a stream, or an .m3u or .pls link):"), "https://")
        if url and url ~= "" and url ~= "https://" then
            local i, err = add_station(url)
            if i then
                sel, anchor, cursor = { [i] = true }, i, i
                show_cursor()
            else
                gfx.error(_("The station cannot be added:") .. "\n" .. tostring(err))
            end
        end
    elseif n == "unstation" then
        local gone, builtin = remove_stations()
        if gone == 0 and builtin then gfx.info(_("The built-in stations cannot be removed.")) end
    elseif n == "tune" then
        if cursor > 0 and stations[cursor] then play_station(cursor) end
    end
    pl_dirty = true
end

local function select_row(i)
    if mods.shift and anchor > 0 then
        sel = {}
        for k = math.min(anchor, i), math.max(anchor, i) do sel[k] = true end
    elseif mods.ctrl then
        sel[i] = not sel[i] or nil
        anchor = i
    else
        sel, anchor = { [i] = true }, i
    end
    cursor = i
end

local function on_list_event(e)
    local L = play_lay
    if e.type == "resize" then
        PW, PH = e.width, e.height
        pl_layout()
        clamp_top()
    elseif e.type == "focus" then
        mods.shift, mods.ctrl = false, false
    elseif e.type == "mouse" then
        if e.kind == "wheel" and inside(L.list, e.x, e.y) then
            top = top + e.wheel * 3                -- the wheel scrolls the list, 3 rows a notch
            clamp_top()
        elseif e.kind == "press" and e.left then
            local ty, thh = thumb()
            if inside(L.tab_files, e.x, e.y) then switch_tab("files")
            elseif inside(L.tab_radio, e.x, e.y) then switch_tab("radio")
            elseif inside(L.list, e.x, e.y) then
                local i = top + (e.y - L.list.y) // L.rowh + 1
                if i <= nrows() then
                    local now = e.time or gfx.clock()
                    if last_click.row == i and now - last_click.t < 400 and not mods.shift and not mods.ctrl then
                        if tab == "radio" then play_station(i) else go_to(i, true) end   -- a double click plays
                        last_click.t = 0
                    else
                        select_row(i)
                        last_click.row, last_click.t = i, now
                    end
                else
                    sel = {}
                end
            elseif inside(L.sb, e.x, e.y) and ty then
                if e.y < ty then top = top - L.visible
                elseif e.y >= ty + thh then top = top + L.visible
                else sb_grab = e.y - ty end
                clamp_top()
            else
                for _, n in ipairs(L.names) do
                    if inside(L[n], e.x, e.y) then do_button(n) break end
                end
            end
        elseif e.kind == "move" and sb_grab then
            local _, thh = thumb()
            if thh then
                local span = L.sb.h - thh
                local f = span > 0 and (e.y - sb_grab - L.sb.y) / span or 0
                top = math.floor(f * (nrows() - L.visible) + 0.5)
                clamp_top()
            end
        elseif e.kind == "release" then
            sb_grab = nil
        end
    elseif e.type == "key" then
        local sc = e.scancode
        if sc == 0x2a or sc == 0x36 then mods.shift = e.pressed return end
        if sc == 0x1d then mods.ctrl = e.pressed return end
        mods.shift, mods.ctrl = e.shift, e.ctrl
        if not e.pressed then return end
        local n = nrows()
        local radio_tab = tab == "radio"
        local function go(i)
            if n == 0 then return end
            i = math.max(1, math.min(n, i))
            if e.shift and anchor > 0 then
                sel = {}
                for k = math.min(anchor, i), math.max(anchor, i) do sel[k] = true end
            else
                sel, anchor = { [i] = true }, i
            end
            cursor = i
        end
        if e.extended and (sc == 0x48 or sc == 0x50) then        -- Up, Down
            local d = sc == 0x48 and -1 or 1
            if e.ctrl and not radio_tab then move_selected(d) else go(cursor + d) end
        elseif e.extended and sc == 0x49 then go(cursor - L.visible)   -- PgUp
        elseif e.extended and sc == 0x51 then go(cursor + L.visible)   -- PgDn
        elseif e.extended and sc == 0x47 then go(1)                    -- Home
        elseif e.extended and sc == 0x4f then go(n)                    -- End
        elseif e.extended and sc == 0x53 then                         -- Del
            if radio_tab then do_button("unstation") else remove_selected() end
        elseif sc == 0x1c and cursor > 0 then                          -- Enter
            if radio_tab then play_station(cursor) else go_to(cursor, true) end
        elseif sc == 0x0f then switch_tab(radio_tab and "files" or "radio")   -- Tab
        elseif e.ctrl and e.char and e.char:lower() == "a" then
            for i = 1, n do sel[i] = true end
        else
            on_player_event(e)                 -- Space, S, N, P, Left, Right, L ...
            return
        end
        show_cursor()
    end
    pl_dirty = true
end

-- ---------------------------------------------------------------------------
-- The equalizer window (eqwin.lua, beside this file)
-- ---------------------------------------------------------------------------
local EX, EY                      -- the player's place: the window opens to its left
local EQW = dofile(DIR .. "/eqwin.lua")({
    gfx = gfx, audio = audio, _ = _, eqs = eqs, PAD = PAD, frame = frame, inside = inside,
    theme = function() return th end,
    font = function() return scale, lh end,
    place = function() return EX, EY end,
    apply = eq_apply, preamp = eq_preamp,
    key = function(e) on_player_event(e) end,
    config_dir = config_dir, make_config_dir = make_config_dir,
})
toggle_eq = EQW.toggle

-- ---------------------------------------------------------------------------
-- The settings, per user
-- ---------------------------------------------------------------------------
-- The equalizer's part: on, the gains, the preamp, Auto, the preset's name
-- (a built-in one by its English name), whether its window is open.
local function eq_settings()
    local g = {}
    for i, v in ipairs(eqs.gains) do g[i] = ("%g"):format(v) end
    return ("eq=%d\neq_gains=%s\neq_pre=%g\neq_auto=%d\neq_preset=%s\neq_window=%d\n"):format(
        eqs.on and 1 or 0, table.concat(g, " "), eqs.pre, eqs.auto and 1 or 0, eqs.preset or "",
        eqs.shown and 1 or 0)
end

-- ... back from the settings' keys and values. Returns whether the window
-- was open.
local function eq_load(kv)
    local g = {}
    for v in (kv.eq_gains or ""):gmatch("%S+") do
        local n = tonumber(v)
        if n then g[#g + 1] = math.max(-12, math.min(12, n)) end
    end
    if #g == #eqs.gains then eqs.gains = g end
    eqs.on = kv.eq == "1"
    eqs.pre = math.max(-12, math.min(12, tonumber(kv.eq_pre) or 0))
    eqs.auto = kv.eq_auto ~= "0"
    eqs.preset = kv.eq_preset or "Flat"
    eq_apply()
    return kv.eq_window == "1"
end

local function save_settings()
    make_config_dir()
    local f = io.open(config_dir .. "/settings", "w")
    if not f then return false end
    f:write(("volume=%d\nshuffle=%d\nrepeat=%s\nview=%s\nplaylist=%d\ntrack=%d\n"):format(
        volume, shuffle and 1 or 0, rep, viz, playlist_shown and 1 or 0, cur))
    f:write(("source=%s\ntab=%s\nstation=%s\n"):format(src, tab, stations[st_cur] and stations[st_cur].url or ""))
    f:write(eq_settings())
    f:close()
    return save_m3u(config_dir .. "/last.m3u") ~= nil
end

-- The settings and the last playlist back. Returns whether the playlist
-- window was shown, and whether the equalizer's was.
local function load_settings()
    local kv = {}
    local f = io.open(config_dir .. "/settings", "r")
    if f then
        for l in f:lines() do
            local k, v = l:match("^([%w_]+)=(.-)%s*$")
            if k then kv[k] = v end
        end
        f:close()
    end
    if tonumber(kv.volume) then set_volume(tonumber(kv.volume)) end
    shuffle = kv.shuffle == "1"
    rep = (kv["repeat"] == "all" or kv["repeat"] == "one") and kv["repeat"] or "off"
    viz = kv.view == "meter" and "meter" or "spectrum"
    load_m3u(config_dir .. "/last.m3u")
    local t = tonumber(kv.track) or 0
    if t >= 1 and t <= #tracks then cur = t end
    make_order()
    load_stations()
    st_cur = 0
    for i, st in ipairs(stations) do if st.url == kv.station then st_cur = i end end
    src = (kv.source == "radio" and st_cur > 0) and "radio" or "file"
    switch_tab(kv.tab == "radio" and "radio" or "files")
    return kv.playlist == "1", eq_load(kv)
end

-- The command line: files added to the list (one already there is played
-- where it is), or one playlist instead of it. The track to play, or nil.
local function take_args(list)
    if #list == 1 and list[1]:lower():match("%.m3u8?$") then
        return (load_m3u(list[1]) or 0) > 0 and 1 or nil
    end
    local first
    for _, f in ipairs(list) do
        local found
        for i, t in ipairs(tracks) do if t.path == f then found = i end end
        if not found then add_paths({ f }) found = #tracks end
        first = first or found
    end
    return first
end

-- ---------------------------------------------------------------------------
-- The boot's self-test: --test file ... plays each file a moment, seeks,
-- pauses, goes on to the next, and prints PASS/FAIL lines.
-- ---------------------------------------------------------------------------
local function self_test(files)
    local ok = true
    local function check(cond, what, got)
        print(("jukebox: %s %s (got %s)"):format(cond and "PASS" or "FAIL", what, tostring(got)))
        ok = ok and cond
    end
    -- The main loop, for a while, or until done() (on a busy machine the
    -- sound may start late: what is waited for, not a fixed time).
    local function run_for(ms, done)
        local stop_at = gfx.clock() + ms
        while gfx.clock() < stop_at and not (done and done()) do
            local e = gfx.wait(10)
            if e.window == win then on_player_event(e) elseif pl and e.window == pl then on_list_event(e)
            elseif EQW.win and e.window == EQW.win then EQW.event(e) end
            if pl and pl_dirty then pl_draw() end
            if EQW.win and EQW.dirty then EQW.draw() end
            pump()
            if gfx.clock() - last_draw >= FRAME_MS then draw() end
        end
    end
    for _, f in ipairs(files) do add_track(f) end
    make_order()
    check(#tracks == #files, "the playlist", #tracks)
    play()
    for k = 1, #files do
        check(state == "playing" and cur == k and info ~= nil,
              ("track %d plays (%s)"):format(k, files[k]), info and info.format or message)
        local len = tracks[cur].seconds or 0
        check(len > 0, ("track %d has a length"):format(k), len)
        bars_max = 0
        local before, t0 = gfx.clock(), elapsed()
        run_for(5000, function()
            return state ~= "playing" or cur ~= k or elapsed() > 0.2 and bars_max > 0.5
        end)
        local t1, real = elapsed(), (gfx.clock() - before) / 1000
        check(t1 > 0.1 and t1 - t0 < real + 0.3, "the time goes on", ("%.2f"):format(t1))
        check(bars_max > 0.5, "the spectrum shows the tone", ("%.2f"):format(bars_max))
        pause()
        local tp = elapsed()
        run_for(200)
        check(state == "paused" and math.abs(elapsed() - tp) < 0.01, "pause holds the time",
              ("%.2f"):format(elapsed()))
        play()
        if len > 0.6 then
            seek(len / 2)
            check(math.abs(elapsed() - len / 2) < 0.05, "seek to the middle", ("%.2f"):format(elapsed()))
        end
        if k < #files then next_track(false) end
    end
    -- The last track ends by itself: repeat off stops.
    seek((tracks[cur].seconds or 0) - 0.1)
    run_for(5000, function() return state == "stopped" end)
    check(state == "stopped", "repeat off: the last track's end stops", state)
    rep = "all"
    play()
    seek((tracks[cur].seconds or 0) - 0.1)
    run_for(5000, function() return cur == 1 end)
    check(state == "playing" and cur == 1, "repeat all: on to the first", cur)
    rep = "one"
    seek((tracks[cur].seconds or 0) - 0.1)
    run_for(1000)
    check(state == "playing" and cur == 1, "repeat one: the same again", cur)
    set_shuffle(true)
    check(#order == #tracks and order[1] == cur, "shuffle: an order with the current first", order[1])
    set_volume(300)
    check(volume == 256, "the volume stops at 256", volume)
    stop()
    check(state == "stopped" and elapsed() == 0, "stop: back to the start", elapsed())

    -- The playlist.
    set_shuffle(false)
    toggle_playlist()
    run_for(200)
    check(pl ~= nil and playlist_shown, "L: the playlist window opens", pl)
    local paths = {}
    for i, t in ipairs(tracks) do paths[i] = t.path end
    local saved = save_m3u("/tmp/jukebox-test")
    check(saved == "/tmp/jukebox-test.m3u", "save: .m3u added to the name", saved)
    clear_list()
    check(#tracks == 0 and cur == 0, "clear", #tracks)
    local n = load_m3u(saved)
    local same = n == #paths
    for i, p in ipairs(paths) do same = same and tracks[i].path == p end
    check(same, "open: the saved playlist comes back", n)
    check(tracks[#tracks].seconds and math.abs(tracks[#tracks].seconds - 0.5) < 1, "... with the lengths", tracks[#tracks].seconds)
    local f = io.open("/tmp/jukebox-rel.m3u", "w")
    f:write("#EXTM3U\r\n#EXTINF:1,A chime\r\nchime.wav\r\n")
    f:close()
    load_m3u("/tmp/jukebox-rel.m3u")
    check(#tracks == 1 and tracks[1].path == "/tmp/chime.wav" and tracks[1].title == "A chime",
          "a relative path, CRLF lines, the #EXTINF title", tracks[1] and tracks[1].path)
    f = io.open("/tmp/jukebox-rel.m3u", "w")
    f:write("#EXTINF:99999999999999999999999,Fr\xE9d\xE9ric, a name long enough to be cut somewhere\nchime.wav\n")
    f:close()
    load_m3u("/tmp/jukebox-rel.m3u")
    check(tracks[1] and tracks[1].seconds == nil and save_m3u("/tmp/jukebox-rel.m3u"), "a length beyond all numbers", #tracks)
    local fine, cut = pcall(fit, pl, tracks[1].title, pl:textwidth("Frederic", 1), 1)
    check(fine and utf8.len(cut) and cut:sub(1, 3) == "Fr\xC3", "a title that is not UTF-8", cut)
    clear_list()
    -- the three test sounds, in a folder of their own (/usr/share/sounds
    -- has more: the system's sounds)
    -- emptied first: the simulator's /tmp outlives a run
    os.execute("rm -r /tmp/jukebox-folder 2>/dev/null; mkdir -p /tmp/jukebox-folder")
    for _k, name in ipairs({ "screenshot.wav", "test-523hz.mp3", "test-784hz.flac" }) do
        local src = io.open("/usr/share/sounds/" .. name, "rb")
        local dst = io.open("/tmp/jukebox-folder/" .. name, "wb")
        if src and dst then dst:write(src:read("a")) end
        if src then src:close() end
        if dst then dst:close() end
    end
    local added = add_folder("/tmp/jukebox-folder")
    check(added == 3 and tracks[1].title == "screenshot" and tracks[3].title == "test-784hz",
          "add folder: its sound files, sorted", added)
    go_to(2, true)
    sel, cursor = { [2] = true }, 2
    move_selected(-1)
    check(tracks[1].title == "test-523hz" and cur == 1 and state == "playing",
          "Ctrl+Up moves the track; the one playing goes with it", tracks[1].title)
    sel, cursor = { [1] = true }, 1
    remove_selected()
    check(#tracks == 2 and cur == 0 and state == "stopped", "removing the track that plays stops it", #tracks)
    run_for(100)

    -- The settings and the command line.
    config_dir = "/tmp/jukebox-config"
    set_volume(100) rep = "one" viz = "meter" cur = 2
    check(save_settings(), "the settings are saved", config_dir)
    set_volume(200) rep = "off" viz = "spectrum" clear_list()
    local shown = load_settings()
    check(volume == 100 and rep == "one" and viz == "meter" and #tracks == 2 and cur == 2 and shown,
          "... and come back, with the playlist", ("%d %s %s %d %d"):format(volume, rep, viz, #tracks, cur))
    local first = take_args({ "/tmp/chime.wav", tracks[1].path })
    check(#tracks == 3 and first == 3, "a file opened is added, and played first", first)
    first = take_args({ saved })
    check(first == 1 and #tracks == #paths, "a playlist opened replaces the list", #tracks)

    -- The radio. No network is needed: a station nobody answers.
    check(#stations >= 6 and stations[1].name == "SomaFM Groove Salad" and not stations[1].own,
          "the built-in stations", #stations)
    switch_tab("radio")
    run_for(50)
    check(tab == "radio" and nrows() == #stations and play_lay.names[1] == "station", "Tab: the radio", nrows())
    local nb = #stations
    local i, err = add_station("ftp://example.org/x")
    check(not i and err ~= nil, "a station's address is http or https", err)
    stations[#stations + 1] = { name = "Mine", url = "http://127.0.0.1:1/stream", own = true }
    stations[#stations + 1] = { name = "127.0.0.1", url = "http://127.0.0.1:2/", own = true, auto = true }
    save_stations()
    load_stations()
    check(#stations == nb + 2 and stations[nb + 1].name == "Mine" and stations[nb + 1].own and stations[nb + 2].auto,
          "the user's stations are saved, and come back", #stations)
    sel = { [1] = true }
    local gone, builtin = remove_stations()
    check(gone == 0 and builtin and #stations == nb + 2, "a built-in station cannot be removed", gone)
    sel = { [nb + 2] = true }
    gone = remove_stations()
    check(gone == 1 and #stations == nb + 1, "the user's station is removed", #stations)
    play_station(nb + 1)
    check(src == "radio" and state == "playing" and radio ~= nil, "a station: connecting", radio and radio:state())
    local t0 = gfx.clock()
    while state == "playing" and gfx.clock() - t0 < 15000 do run_for(100) end
    check(state == "stopped" and message ~= nil, "a station nobody answers: an error, stopped", message)
    message = nil
    go_to(1, false)
    check(src == "file" and radio == nil, "a track chosen: the files again", src)

    -- The equalizer window (E2).
    go_to(1, true)
    run_for(200)
    on_player_event({ type = "key", pressed = true, char = "e", scancode = 0x12 })
    run_for(100)
    check(EQW.win ~= nil and eqs.shown, "E: the equalizer window", EQW.win)
    local sy, sdb = EQW.slider_y, EQW.slider_db
    local r6 = EQW.lay.slider[6]
    local top, mid, bot = sdb(r6, sy(r6, 12)), sdb(r6, sy(r6, 0)), sdb(r6, sy(r6, -12))
    check(top == 12 and mid == 0 and bot == -12 and sy(r6, 12) < sy(r6, -12),
          "a slider: +12 dB at the top, 0 in the middle, -12 at the bottom", ("%s %s %s"):format(top, mid, bot))
    check(sdb(r6, r6.y - 50) == 12 and sdb(r6, r6.y + r6.h + 50) == -12,
          "... and held there past its ends", sdb(r6, r6.y - 50))
    local cx = r6.x + r6.w // 2
    EQW.event({ type = "mouse", kind = "press", left = true, x = cx, y = sy(r6, 12) })
    EQW.event({ type = "mouse", kind = "move", x = cx, y = r6.y - 40 })
    EQW.event({ type = "mouse", kind = "release", x = cx, y = r6.y - 40 })
    check(eqs.on and eqs.gains[6] == 12, "the 1 kHz slider dragged to the top: +12 dB, the EQ on", eqs.gains[6])
    local resp = eq and eq:response({ 1000, 100 }) or { 99, 99 }
    check(math.abs(resp[1]) < 0.3 and math.abs(resp[2] + 12) < 0.5,
          "the stream's filter follows (Auto: preamp -12)", ("%.1f %.1f"):format(resp[1], resp[2]))
    -- Heard: a 1 kHz and a 100 Hz tone through a filter set as the player
    -- sets its own (+12 dB at 1 kHz; Auto takes 12 off, then without it).
    local function tone_gain(f, freq)
        local t, n = {}, 4096
        for i = 0, n - 1 do
            local v = math.floor(4000 * math.sin(2 * math.pi * freq * i / 44100))
            t[#t + 1], t[#t + 2] = v, v
        end
        local pcm = string.pack("<" .. ("i2"):rep(#t), table.unpack(t))
        f:reset()
        local out = f:process(pcm)
        local function power(s)
            local sum = 0
            for i = 2049, n do sum = sum + string.unpack("<i2", s, (i - 1) * 4 + 1) ^ 2 end
            return sum
        end
        return math.sqrt(power(out) / power(pcm))
    end
    local heard = audio.eq(44100, 2)
    heard:set(eqs.gains, eq_preamp())
    local g1k, g100 = tone_gain(heard, 1000), tone_gain(heard, 100)
    check(math.abs(g1k - 1) < 0.08 and math.abs(g100 - 0.25) < 0.03,
          "heard: 1 kHz as loud as before, 100 Hz a quarter (Auto)", ("%.2f %.2f"):format(g1k, g100))
    eqs.auto = false
    heard:set(eqs.gains, eq_preamp())
    g1k = tone_gain(heard, 1000)
    eqs.auto = true
    check(math.abs(g1k - 3.98) < 0.3, "heard without Auto: 1 kHz four times as loud", ("%.2f"):format(g1k))
    EQW.event({ type = "key", pressed = true, extended = true, scancode = 0x50 })
    check(EQW.focus == 6 and eqs.gains[6] == 11, "Down: 1 dB less", eqs.gains[6])
    run_for(400)
    local ahead = stream and cap - stream:space() or -1
    check(ahead >= 0 and ahead <= math.floor(EQ_AHEAD * info.rate) + CHUNK,
          "with the window open, the ring holds about 0.2 s", ahead)
    local rr = EQW.lay.reset
    EQW.event({ type = "mouse", kind = "press", left = true, x = rr.x + 2, y = rr.y + 2 })
    check(eqs.gains[6] == 0 and eq_preamp() == 0, "Reset: flat", eqs.gains[6])
    check(bars_max > 0, "it plays on through the equalizer", bars_max)
    toggle_eq()
    check(EQW.win == nil and not eqs.shown, "E again: closed", EQW.win)

    -- Presets and settings (E3).
    EQW.reset()
    EQW.step_preset(1)
    check(eqs.preset == "Rock" and eqs.gains[1] == 5 and eqs.gains[10] == 5 and eqs.on,
          "the next preset after Flat: Rock, applied", eqs.preset)
    EQW.step_preset(-1)
    EQW.step_preset(-1)
    local last = EQW.presets[#EQW.presets]
    check(eqs.preset == last.name, "back past Flat: round to the last", eqs.preset)
    EQW.set(3, 2)
    check(eqs.preset == "" and EQW.preset_label() == _("Custom"), "a slider moved: Custom", eqs.preset)
    local file = "/tmp/jukebox-presets"
    local mine = { { name = "Late night", gains = { 1, 2, -1.5, 0, 0, 0, 0, 0, 3, 12 }, pre = -3, auto = false },
                   { name = "x", gains = { -12, 0, 0, 0, 0, 0, 0, 0, 0, 0 }, pre = 0, auto = true } }
    local wrote = EQW.write_presets(file, mine)
    local back = EQW.read_presets(file)
    local same = wrote and #back == 2
    for k = 1, 2 do
        local a, b = mine[k], back[k] or {}
        same = same and a.name == b.name and a.pre == b.pre and a.auto == b.auto
        for i = 1, 10 do same = same and b.gains and a.gains[i] == b.gains[i] end
    end
    check(same, "presets written and read back: the same", #back)
    local f = io.open(file, "w")
    f:write("# a comment\n\n1 2 3 4 5 6 7 8 9 10 0 1 Good one\n1 2 3 Too short\n",
            "13 0 0 0 0 0 0 0 0 0 0 1 Too loud\n0 0 0 0 0 0 0 0 0 0 0 2 Bad auto\n",
            "0 0 0 0 0 0 0 0 0 0 0 1\n-2 0 0 0 0 0 0 0 0 0 -12 0  Spaced  name \n")
    f:close()
    back = EQW.read_presets(file)
    check(#back == 2 and back[1].name == "Good one" and back[2].name == "Spaced  name" and back[2].pre == -12,
          "a file's bad lines are skipped", #back)
    os.remove(file)
    local n0 = #EQW.presets
    check(not EQW.save_preset("Rock") and not EQW.save_preset("  "), "Save as: not a built-in name, not empty", n0)
    local home_file = EQW.file
    EQW.file = "/tmp/jukebox-own.presets"           -- not the user's own
    os.remove(EQW.file)
    local saved = EQW.save_preset("Boot test")
    check(saved and #EQW.presets == n0 + 1 and eqs.preset == "Boot test" and EQW.presets[n0 + 1].gains[3] == 2,
          "Save as: an own preset", #EQW.presets)
    check(not EQW.delete_preset("Rock"), "a built-in preset cannot be deleted", "Rock")
    check(EQW.delete_preset("Boot test") and #EQW.presets == n0 and eqs.preset == "",
          "Delete: the own preset goes", #EQW.presets)
    os.remove(EQW.file)
    EQW.file = home_file
    EQW.load_presets()
    eqs.on, eqs.gains, eqs.pre, eqs.auto, eqs.preset, eqs.shown = true, { 1, 2, 3, 4, 5, 6, 7, 8, 9, -1.5 }, -4,
                                                                  false, "Jazz", true
    local kv = {}
    for k, v in eq_settings():gmatch("([%w_]+)=(.-)\n") do kv[k] = v end
    eqs.on, eqs.gains, eqs.pre, eqs.auto, eqs.preset = false, { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 }, 0, true, "Flat"
    local window = eq_load(kv)
    check(eqs.on and eqs.gains[10] == -1.5 and eqs.pre == -4 and not eqs.auto and eqs.preset == "Jazz" and window,
          "the equalizer in the settings, and back", kv.eq_gains)
    eqs.shown = false
    eqs.on = false
    stop()
    switch_tab("files")
    toggle_playlist()
    check(pl == nil and not playlist_shown, "L again: hidden", pl)
    print(ok and "jukebox: all passed" or "jukebox: FAILED")
    return ok
end

-- The radio's self-test, run by radioserve (the tests pack), a pretend
-- station on 127.0.0.1:port: adding it from a playlist link, playing it
-- (its name and song titles, the spectrum), pausing, playing again, its end.
local function radio_self_test(port)
    local ok = true
    local function check(cond, what, got)
        print(("jukebox: %s %s (got %s)"):format(cond and "PASS" or "FAIL", what, tostring(got)))
        ok = ok and cond
    end
    local function run_until(cond, ms)              -- the main loop, until cond() or ms
        local stop_at = gfx.clock() + ms
        while gfx.clock() < stop_at and not cond() do
            local e = gfx.wait(10)
            if e.window == win then on_player_event(e) elseif pl and e.window == pl then on_list_event(e)
            elseif EQW.win and e.window == EQW.win then EQW.event(e) end
            if pl and pl_dirty then pl_draw() end
            if EQW.win and EQW.dirty then EQW.draw() end
            pump()
            if gfx.clock() - last_draw >= FRAME_MS then draw() end
        end
        return cond()
    end
    local base = "http://127.0.0.1:" .. port
    config_dir = "/tmp/jukebox-radio"
    load_stations()
    local nb = #stations
    local i, err = add_station(base .. "/list.m3u")
    check(i == nb + 1 and stations[i].url == base .. "/stream.mp3" and stations[i].auto,
          "Add station: a playlist link gives its stream", i and stations[i].url or err)
    i, err = add_station(base .. "/nothing")
    check(i == nil and err ~= nil, "Add station: a 404 is refused", err)
    show_playlist()
    switch_tab("radio")
    play_station(nb + 1)
    local song
    bars_max = 0
    run_until(function()
        song = radio and radio:title() or song
        return state ~= "playing" or (stream ~= nil and song ~= nil and bars_max > 0.3)
    end, 10000)
    check(state == "playing" and stream ~= nil, "the station plays", state)
    check(song ~= nil and song:match("^Song %u$") ~= nil, "the song now playing, from the stream", song)
    check(bars_max > 0.3, "the spectrum shows the station", ("%.2f"):format(bars_max))
    check(stations[nb + 1].name == "LeptOS Test FM" and not stations[nb + 1].auto,
          "the station's own name replaces its host", stations[nb + 1].name)
    pause()
    check(state == "paused" and radio == nil and stream == nil, "Pause stops the station", state)
    play()
    check(state == "playing" and radio ~= nil, "Play connects again", radio and radio:state())
    run_until(function() return state ~= "playing" end, 15000)
    check(state == "stopped" and message == _("The station ended the stream"),
          "the server ending the stream stops it", message)
    message = nil
    load_stations()
    check(#stations == nb + 1 and stations[nb + 1].name == "LeptOS Test FM",
          "the learnt name was saved", stations[#stations].name)
    st_cur = #stations
    next_track(false)
    check(st_cur == 1 and state == "stopped" and src == "radio", "Next after the last station: the first", st_cur)
    hide_playlist()
    print(ok and "jukebox: radio passed" or "jukebox: radio FAILED")
    return ok
end

-- ---------------------------------------------------------------------------
-- Start
-- ---------------------------------------------------------------------------
math.randomseed(math.floor(gfx.clock()))
local args = { ... }
local testing = args[1] == "--test"
if testing then table.remove(args, 1) end
local radio_port = args[1] == "--radio-test" and tonumber(args[2]) or nil

win = assert(gfx.open(360, 200, "Jukebox"))
scale, lh = win:uifont()
layout()
win:close()                                         -- again at the real size
-- The player near the screen's top right, the playlist under it (the
-- title bar is 22 pixels, the borders a few).
local sw = gfx.screen()
local wx, wy = math.max(0, sw - W - 32), 64
win = assert(gfx.open(W, H, "Jukebox", { x = wx, y = wy }))
scale, lh = win:uifont()
PX, PY, PW = wx, wy + H + 34, W
EX, EY = wx, wy

if testing or radio_port then
    local ok
    if radio_port then ok = radio_self_test(radio_port) else ok = self_test(args) end
    close_track()
    if pl then pl:close() end
    if EQW.win then EQW.win:close() end
    win:close()
    os.exit(ok and 0 or 1)
end

local show_list, show_eq = load_settings()
local first = take_args(args)
win:focus()                                         -- started by the user: the keys
if show_list then show_playlist() end
if show_eq then EQW.show() win:focus() end
draw()
if first then go_to(first, true) end

local running = true
while running do
    local e = gfx.wait(20)
    if e.type == "close" and e.window == win then
        running = false
    elseif e.type == "close" and pl and e.window == pl then
        hide_playlist()                     -- closing the playlist only hides it
    elseif e.type == "close" and EQW.win and e.window == EQW.win then
        EQW.hide()
    elseif e.type == "look" then
        th = gfx.theme(e.theme)
        scale, lh = win:uifont()
        if pl then pscale, plh = pl:uifont() pl_layout() pl_dirty = true end
        if EQW.win then EQW.hide() EQW.show() end   -- another font: another size
    elseif e.window == win then
        on_player_event(e)
    elseif pl and e.window == pl then
        on_list_event(e)
    elseif EQW.win and e.window == EQW.win then
        EQW.event(e)
    end
    pump()
    if gfx.clock() - last_draw >= FRAME_MS then draw() end
    if pl and (pl_dirty or cur ~= drawn_cur or state ~= drawn_state
               or (src == "radio" and st_cur or 0) ~= drawn_st) then pl_draw() end
    if EQW.win and EQW.dirty then EQW.draw() end
end
save_settings()
close_track()
if pl then pl:close() end
if EQW.win then EQW.win:close() end
win:close()
