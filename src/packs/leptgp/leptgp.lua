-- LeptOS GP: a time trial in a 1960s grand prix car.
--
-- The cars are the front-engined "cigars" of the early sixties: a long thin
-- body, the driver sitting up in the open behind a small screen, four bare
-- wheels. Everything is drawn in code from rectangles, trapezoids and
-- ellipses. The road is "pseudo-3D", the way racing games of the 1980s drew
-- it: a list of flat road segments projected onto the screen one by one.
--
-- The race is against the clock only: choose a track (the oval "0", the
-- figure "8", or a generated one, known by its number) and 3, 5, 10 or 15
-- laps, and whether oil, potholes and rocks lie on the road. Each track,
-- lap count and hazard setting has a table of the ten best times, kept in
-- the user's own folder (LOCALAPPDATA/leptgp/scores); a race with a lap
-- spent more than 3 s off the road does not count.
--
-- Keys in the menu: Up/Down choose, Left/Right change, Enter starts,
-- digits type a generated track's number, N a new random one, Esc quits.
-- Settings (in the menu): the game's volumes (master, music, sound
-- effects) and the race keys, two for each action.
--
-- A game controller works too (gfx 1.8, the first one plugged in): the
-- left stick steers, the right trigger is the throttle and the left one
-- the brake, both by how far they are pressed; Start pauses, Y shows and
-- hides the ghost, Back restarts. In the menus the D-pad or the stick
-- choose, A is Enter and B is Esc. Crashes and bumps rumble.

local gfx = require "gfx"
-- The game's words in the user's language (sys 1.2; the catalogs are in the
-- pack's locale/). `__` is the throwaway name, so `_` is always this.
local _, ngettext = function(s) return s end, function(one, many, n) return n == 1 and one or many end
do
    local ok, sys = pcall(require, "sys")
    if ok and sys.gettext then _, ngettext = sys.gettext("leptgp") end
end

-- Achievements and stats (require "game", libgame: docs/games.md). The pack
-- declares them (achievements.json); the player's progress is theirs. nil
-- when the system has no "game" module or the game did not come from its
-- pack (run by hand): then it plays the same, without them.
local achieve
do
    local ok, game = pcall(require, "game")
    if ok and game.init() then achieve = game end
end

-- The window's size: 640 x 400 to start with, the whole screen when it is
-- maximised (a "resize" event). Everything is drawn from W and H.
local W, H = 640, 400
local win = assert(gfx.open(W, H, "LeptOS GP", { resizable = true }))

-- ---- Colours ---------------------------------------------------------------------

local C = {
    sky_top = 0x3E6FA8, sky_low = 0xA9C8E6,
    grass = 0x3F7A34, grass_dark = 0x376D2E,
    road = 0x6E6E6E, kerb_red = 0xC0392B, kerb_white = 0xEDEDED,
    text = 0xF5F5F5, dim = 0xB8C4CF, gold = 0xF2C14E, panel = 0x1E2A36,
    body = 0xC0392B, body_dark = 0x8E2A20, tyre = 0x1A1A1A, tyre_hi = 0x3A3A3A,
    helmet = 0xF2F2F2, visor = 0x22303C, metal = 0x9AA3AB, roundel = 0xF5F5F5,
}

-- The ghost car: the same car, pale blue and washed out.
local GHOST_PAL = {
    body = 0x9FB8D6, body_dark = 0x7F98B6, tyre = 0x6C7A8A, tyre_hi = 0x8090A0,
    helmet = 0xDCE6F0, visor = 0x6C7A8A, metal = 0xB8C6D4, roundel = 0xDCE6F0,
}
local ghost_shown = true        -- G in a race hides and shows the ghost
local has_focus = true          -- the window has the keyboard: the controller counts
local menu_dirty = true         -- the menu is to be drawn again

-- ---- Text ------------------------------------------------------------------------
-- All the game's text is in Racing Sans One (SIL Open Font License, OFL.txt),
-- which ships in the pack beside this script: it has the accented letters
-- the translations need. A size is a name (title, big, menu, small) or
-- pixels; each size is baked once, when first used. Without the font file the built-in font
-- stands in, scaled up.

local DIR = ((arg and arg[0]) or ""):match("^(.*)/") or "."
local FONT_FILE = DIR .. "/RacingSansOne-Regular.ttf"
-- A baked font keeps its glyphs in 512 KiB: at 44 px ASCII and the Latin
-- letters (rat/charset.h) all fit.
local SIZES = { title = 44, big = 30, menu = 22, small = 16 }
local fonts = {}                -- px -> { font, line height } or false

local function font_at(px)
    local f = fonts[px]
    if f == nil then
        local fo, h = gfx.loadfont(FONT_FILE, px)
        f = fo and { fo, h } or false
        fonts[px] = f
    end
    return f
end

-- Draw `s` at x, y (the top of the line); with draw == false only measure.
-- Returns the width and the line height.
local function text(x, y, s, color, size, draw)
    local px = SIZES[size] or size
    local f = font_at(px)
    if f then
        win:setfont(f[1])
        if draw ~= false then win:text(x, y, s, color, 1) end
        local w = win:textwidth(s, 1)
        win:setfont(nil)
        return w, f[2]
    end
    local scale = math.max(1, px // 10)
    if draw ~= false then win:text(x, y, s, color, scale) end
    return win:textwidth(s, scale), 8 * scale
end

local function text_width(s, size)
    return (text(0, 0, s, 0, size, false))
end

local function line_height(size)
    local __, h = text(0, 0, "", 0, size, false)
    return h
end

local function centred(y, s, color, size)
    text((W - text_width(s, size)) // 2, y, s, color, size)
end

local function shadowed(x, y, s, color, size)
    text(x + 2, y + 2, s, 0x000000, size)
    text(x, y, s, color, size)
end

-- ---- The car, seen from behind ----------------------------------------------------
-- (cx, by) is the bottom centre, s the size (1 = about 150 pixels wide).
-- `pal` overrides colours (the ghost is a pale one); `steer` -1..1 turns the
-- front wheels and leans the driver's head.

local function car(cx, by, s, pal, steer)
    pal = pal or C
    steer = steer or 0
    local function R(x, y, w, h, c)     -- a rectangle in car units, centred on cx
        win:fill(math.floor(cx + x * s), math.floor(by - (y + h) * s),
                 math.max(1, math.floor(w * s)), math.max(1, math.floor(h * s)), c)
    end
    local function E(x, y, rx, ry, c)   -- an ellipse in car units
        win:ellipse(math.floor(cx + x * s), math.floor(by - y * s),
                    math.max(1, math.floor(rx * s)), math.max(1, math.floor(ry * s)), c)
    end
    local function T(y1, hw1, y2, hw2, c)   -- a trapezoid, centred
        win:trapezoid(math.floor(cx), math.floor(by - y1 * s), hw1 * s,
                      math.floor(cx), math.floor(by - y2 * s), hw2 * s, c)
    end
    local f = steer * 4                 -- how far the front wheels show turned

    -- Front wheels, far away and narrow, peeking out beside the nose.
    R(-58 + f, 22, 14, 26, pal.tyre)
    R(44 + f, 22, 14, 26, pal.tyre)
    -- The suspension: thin arms out to the rear wheels.
    R(-62, 20, 124, 3, pal.metal)
    R(-62, 32, 124, 2, pal.metal)
    -- The body: the cigar's tail, seen from behind and above: round
    -- shoulders at the cockpit, narrowing to a rounded tip towards us.
    T(10, 12, 46, 27, pal.body)
    E(0, 46, 27, 9, pal.body)
    E(0, 10, 12, 7, pal.body_dark)      -- the tail's tip
    T(50, 26, 55, 20, pal.body_dark)    -- the cockpit's rim
    -- The roundel with the number.
    E(0, 28, 11, 11, pal.roundel)
    local npx = math.max(8, math.floor(16 * s))
    local nw, nh = text(0, 0, "7", 0, npx, false)
    text(math.floor(cx - nw / 2), math.floor(by - 28 * s - nh / 2), "7", pal.body_dark, npx)
    -- Exhausts: two pipes out at the side, ending at the back.
    R(24, 12, 14, 4, pal.metal)
    R(24, 18, 14, 3, pal.metal)
    -- The driver: shoulders, helmet, visor (the head leans into the turn).
    local lean = steer * 3
    R(-14, 52, 28, 8, pal.visor)
    E(lean, 68, 11, 11, pal.helmet)
    R(lean - 9, 64, 18, 4, pal.visor)
    -- The small screen in front of him.
    R(-16, 56, 32, 3, pal.metal)
    -- Rear wheels: big, bare, with a highlight on the tread.
    for __, x in ipairs({ -78, 52 }) do
        R(x, 0, 26, 40, pal.tyre)
        R(x + 3, 4, 4, 32, pal.tyre_hi)
        R(x + 8, 15, 10, 10, pal.metal)      -- the wire wheel's hub
    end
end

-- ---- The menu ---------------------------------------------------------------------

local TRACKS = { "oval", "eight", "generated" }
local TRACK_NAMES = { oval = _("The Oval  \"0\""), eight = _("Figure Eight  \"8\""),
                      generated = _("Generated") }
local function generated_name(seed, gap) return TRACK_NAMES.generated .. (gap or " ") .. "#" .. seed end
local LAPS = { 3, 5, 10, 15 }
local HAZARDS = { "Off", "Some", "Many" }      -- oil, potholes and rocks on the road
-- HAZARDS is in the score file's keys, so it stays English; this is shown.
local HAZARD_TEXT = { Off = _("Off"), Some = _("Some"), Many = _("Many") }

-- ---- The world --------------------------------------------------------------------
-- World units: U to the metre. The road is 12 m wide; one segment is 2.4 m.

local U        = 1000 / 6       -- world units per metre
local ROAD     = 1000           -- half the road's width (6 m)
local SEG      = 400            -- one segment (2.4 m)
local SEG_M    = SEG / U        -- the same, in metres
local CAM_H    = 700            -- the camera's height above the road
local DEPTH    = 1 / math.tan(math.rad(100 / 2))   -- 100 degree field of view
local DRAW     = 150            -- segments drawn ahead (360 m)
local PLAYER_Z = CAM_H * DEPTH  -- the car is this far in front of the camera
local RUMBLE   = 3              -- segments per kerb stripe

local MAX_SPEED   = 72.2 * U    -- 260 km/h, in units a second
local KMH         = 260 / MAX_SPEED
local ACCEL       = MAX_SPEED / 4       -- full throttle, falling off near the top
local BRAKE       = MAX_SPEED / 2.2
local COAST       = MAX_SPEED / 14
local GRASS_MAX   = MAX_SPEED * 0.35    -- the most the grass allows
local GRASS_DRAG  = MAX_SPEED / 1.5
local STEER       = 1.8                 -- road half-widths a second, at speed
local CENTRIFUGAL = 240                 -- a 150 m bend at 260 km/h takes full lock
local BRIDGE_H    = 7 * U               -- the figure eight's bridge

-- ---- Building a track -------------------------------------------------------------
-- Every track is a closed polygon of corner points (metres), driven in order;
-- each corner is rounded off by an arc of its own radius. A straight runs
-- from one arc to the next. Because the polygon is closed, so is the track,
-- and the headings of its arcs add up to the polygon's total turning: 360
-- degrees for a plain loop, 0 for the figure eight, whose two loops turn
-- opposite ways.

local track                     -- { segs, len, name, id, map, ... }

local function wrap_angle(a)
    while a > math.pi do a = a - 2 * math.pi end
    while a < -math.pi do a = a + 2 * math.pi end
    return a
end

-- corners: { {x, y, r [, joined]}, ... } in metres; two neighbouring corners
-- both marked `joined` share their straight wholly between their arcs (a
-- hairpin's two halves: no straight between them). tags[i] (optional) names the
-- straight that leaves corner i ("over", "under"). Returns the segments,
-- each { dh = heading change, tag = straight's tag or nil, arc = turn sign }.
local function build_segments(corners, tags)
    local n = #corners
    local turn, dist, rad = {}, {}, {}
    for i = 1, n do
        local p0 = corners[(i - 2) % n + 1]
        local p1 = corners[i]
        local p2 = corners[i % n + 1]
        local a_in = math.atan(p1[2] - p0[2], p1[1] - p0[1])
        local a_out = math.atan(p2[2] - p1[2], p2[1] - p1[1])
        turn[i] = wrap_angle(a_out - a_in)
        dist[i] = math.sqrt((p2[1] - p1[1]) ^ 2 + (p2[2] - p1[2]) ^ 2)   -- to the next corner
        rad[i] = p1[3]
    end
    -- An arc must leave room on both its straights: the tangent length
    -- r * tan(turn / 2) of two neighbouring corners may use at most 90% of the
    -- straight between them (all of it for two joined corners). Shrink radii
    -- until it fits.
    for __ = 1, 20 do
        for i = 1, n do
            local j = i % n + 1
            local ti = rad[i] * math.tan(math.abs(turn[i]) / 2)
            local tj = rad[j] * math.tan(math.abs(turn[j]) / 2)
            local room = (corners[i][4] and corners[j][4]) and dist[i] * 1.0001 or dist[i] * 0.9
            if ti + tj > room then
                local k = room / (ti + tj)
                rad[i], rad[j] = rad[i] * k, rad[j] * k
            end
        end
    end
    local segs = {}
    local function emit(count, dh, tag, arc)
        for __ = 1, count do
            segs[#segs + 1] = { dh = dh, tag = tag, arc = arc }
        end
    end
    for i = 1, n do
        local j = i % n + 1
        -- Corner i's arc ...
        local len = rad[i] * math.abs(turn[i])
        local count = math.max(1, math.floor(len / SEG_M + 0.5))
        emit(count, turn[i] / count, nil, turn[i] > 0 and 1 or -1)
        -- ... then the straight to corner j.
        local ti = rad[i] * math.tan(math.abs(turn[i]) / 2)
        local tj = rad[j] * math.tan(math.abs(turn[j]) / 2)
        local straight = dist[i] - ti - tj
        emit(math.max(0, math.floor(straight / SEG_M + 0.5)), 0, tags and tags[i], nil)
    end
    return segs
end

-- Start the lap a third of the way along the longest straight: the line,
-- then the pits and grandstand after it.
local function rotate_to_start(segs)
    local best_at, best_len, run_at, run = 1, 0, nil, 0
    for i = 1, #segs * 2 do
        local s = segs[(i - 1) % #segs + 1]
        if s.dh == 0 then
            if run == 0 then run_at = i end
            run = run + 1
            if run > best_len and run <= #segs then best_at, best_len = run_at, run end
        else
            run = 0
        end
    end
    local start = (best_at - 1 + best_len // 3) % #segs
    local out = {}
    for i = 1, #segs do out[i] = segs[(start + i - 1) % #segs + 1] end
    return out
end

local function smoothstep(t)
    t = math.max(0, math.min(1, t))
    return t * t * (3 - 2 * t)
end

-- Heights: on the figure eight a bridge carries the "over" straight across
-- the "under" one at their middles; a generated track gets gentle hills, a
-- sum of waves that each fit the lap a whole number of times (so the end
-- meets the start).
local function set_heights(segs, hills)
    local n = #segs
    for i = 1, n do segs[i].y = 0 end
    -- The middle of each tagged straight.
    local function middle(tag)
        local first, last
        for i = 1, n do
            if segs[i].tag == tag then
                first = first or i
                last = i
            end
        end
        return first and (first + last) // 2
    end
    local over, under = middle("over"), middle("under")
    if over then
        local ramp, deck = math.floor(80 / SEG_M), math.floor(18 / SEG_M)
        for d = -(ramp + deck), ramp + deck do
            local i = (over - 1 + d) % n + 1
            local t = (ramp + deck - math.abs(d)) / ramp
            segs[i].y = BRIDGE_H * smoothstep(t)
            if math.abs(d) <= deck then segs[i].bridge = true end
        end
        segs[(under - 1) % n + 1].overpass = true
    end
    if hills then
        for __, h in ipairs(hills) do
            for i = 1, n do
                local t = (i - 1) / n
                segs[i].y = segs[i].y + h.a * U * math.sin(2 * math.pi * (h.k * t) + h.p)
            end
        end
    end
end

-- The shapes, in metres.
local SHAPES = {}

function SHAPES.oval()
    return { { -650, -170, 160 }, { 650, -170, 160 }, { 650, 170, 160 }, { -650, 170, 160 } }
end

-- The figure eight: a bow-tie, two long straights crossing in the middle.
-- Corner 2's straight runs over the bridge, corner 4's under it.
function SHAPES.eight()
    return { { -700, -380, 230 }, { -700, 380, 230 }, { 700, -380, 230 }, { 700, 380, 230 } },
           { [2] = "over", [4] = "under" }
end

-- ---- Variety for generated tracks: a right angle and a hairpin ----

local function hypot(x, y) return math.sqrt(x * x + y * y) end

-- The turn at corner i of a closed polygon (radians, left > 0).
local function corner_turn(corners, i)
    local n = #corners
    local p0, p1, p2 = corners[(i - 2) % n + 1], corners[i], corners[i % n + 1]
    return wrap_angle(math.atan(p2[2] - p1[2], p2[1] - p1[1]) - math.atan(p1[2] - p0[2], p1[1] - p0[1]))
end

-- The distance between segments p1-p2 and p3-p4 (0 if they cross).
local function segment_gap(p1, p2, p3, p4)
    local function cross(o, a, b) return (a[1] - o[1]) * (b[2] - o[2]) - (a[2] - o[2]) * (b[1] - o[1]) end
    local d1, d2 = cross(p3, p4, p1), cross(p3, p4, p2)
    local d3, d4 = cross(p1, p2, p3), cross(p1, p2, p4)
    if ((d1 > 0) ~= (d2 > 0)) and ((d3 > 0) ~= (d4 > 0)) then return 0 end
    local function point_gap(p, a, b)
        local dx, dy = b[1] - a[1], b[2] - a[2]
        local t = ((p[1] - a[1]) * dx + (p[2] - a[2]) * dy) / math.max(1e-9, dx * dx + dy * dy)
        t = math.max(0, math.min(1, t))
        return hypot(p[1] - a[1] - t * dx, p[2] - a[2] - t * dy)
    end
    return math.min(point_gap(p1, p3, p4), point_gap(p2, p3, p4), point_gap(p3, p1, p2), point_gap(p4, p1, p2))
end

-- Are the edges at the corners in `changed` at least `gap` metres from
-- every edge they do not touch? (Only those: the rest of the outline was
-- fine before.)
local function clear_of_rest(corners, changed, gap)
    local n = #corners
    local mine = {}
    for __, c in ipairs(changed) do
        mine[(c - 2) % n + 1] = true            -- the edge into the corner
        mine[c] = true                          -- and the edge out of it
    end
    for e in pairs(mine) do
        for f = 1, n do
            local touching = f == e or f % n + 1 == e or e % n + 1 == f
            if not touching then
                local g = segment_gap(corners[e], corners[e % n + 1], corners[f], corners[f % n + 1])
                if g < gap then return false end
            end
        end
    end
    return true
end

-- One corner of exactly 90 degrees: the next corner moves so that the road
-- leaves corner i at a right angle (to the left, as the loop turns). Tried
-- at each corner in turn from a random one; the first that leaves room for
-- the road everywhere wins. The right angle gets a tight radius.
local function add_right_angle(corners, u_start, u_radius)
    local n = #corners
    local first = math.floor(u_start * n)
    for k = 0, n - 1 do
        local i = (first + k) % n + 1
        local j = i % n + 1
        local p0, p1, old = corners[(i - 2) % n + 1], corners[i], corners[j]
        local dl = hypot(p1[1] - p0[1], p1[2] - p0[2])
        local dx, dy = (p1[1] - p0[1]) / dl, (p1[2] - p0[2]) / dl
        local len = hypot(old[1] - p1[1], old[2] - p1[2])
        corners[j] = { p1[1] - dy * len, p1[2] + dx * len, old[3] }       -- turned left 90
        if math.abs(corner_turn(corners, j)) <= math.rad(120) and
           clear_of_rest(corners, { i, j }, 40) then
            corners[i][3] = 40 + u_radius * 40
            return true
        end
        corners[j] = old
    end
    return false
end

-- One hairpin: a finger pushed out from the longest edge that has room.
-- The road turns right out of the edge, runs out, turns 180 degrees left at
-- the tip (two joined 90 degree corners, nothing between them) and comes
-- back to turn right again onto the edge.
local function add_hairpin(corners, u_radius, u_length)
    local n = #corners
    local order = {}
    for i = 1, n do order[i] = i end
    local function edge_len(i)
        local a, b = corners[i], corners[i % n + 1]
        return hypot(b[1] - a[1], b[2] - a[2])
    end
    table.sort(order, function(a, b) return edge_len(a) > edge_len(b) end)
    local r = 35 + u_radius * 25                -- the tip's radius
    local w = 2 * r                             -- the legs' distance
    local L = 150 + u_length * 110              -- how far the finger reaches out
    for __, i in ipairs(order) do
        local a, b = corners[i], corners[i % n + 1]
        local le = edge_len(i)
        if le >= w + 160 then
            local dx, dy = (b[1] - a[1]) / le, (b[2] - a[2]) / le
            local nx, ny = dy, -dx              -- right of the road: outwards
            local m1, m2 = le / 2 - w / 2, le / 2 + w / 2
            local b1 = { a[1] + dx * m1, a[2] + dy * m1, 20 }
            local b2 = { a[1] + dx * m2, a[2] + dy * m2, 20 }
            local f1 = { b1[1] + nx * L, b1[2] + ny * L, r, true }
            local f2 = { b2[1] + nx * L, b2[2] + ny * L, r, true }
            for k, c in ipairs({ b1, f1, f2, b2 }) do table.insert(corners, i + k, c) end
            if clear_of_rest(corners, { i + 1, i + 2, i + 3, i + 4 }, 40) then
                return true
            end
            for __ = 1, 4 do table.remove(corners, i + 1) end
        end
    end
    return false
end

-- A generated track: 6..11 corners around a circle, at increasing angles
-- (so the outline never crosses itself), each at its own distance from the
-- middle, with its own radius; and three gentle hill waves. Then, rolled
-- once per track: a 20% chance of a right-angle corner and a 10% chance of
-- a hairpin, so tracks are not all alike. Returns the features it added.
function SHAPES.generated(seed)
    math.randomseed(seed)
    local n = math.random(6, 11)
    local corners = {}
    local R = 450 + math.random() * 350
    for i = 1, n do
        local a = (i - 1 + (math.random() - 0.5) * 0.6) * 2 * math.pi / n
        local r = R * (0.65 + math.random() * 0.6)
        corners[i] = { math.cos(a) * r, math.sin(a) * r, 50 + math.random() * 170 }
    end
    local hills = {}
    for k = 2, 4 do
        hills[#hills + 1] = { k = k, a = math.random() * 9 / k, p = math.random() * 2 * math.pi }
    end
    -- Every roll happens whatever the outcome, so the random numbers each
    -- feature uses are always the same ones for a seed.
    local roll_right, roll_hairpin = math.random(), math.random()
    local u = { math.random(), math.random(), math.random(), math.random() }
    local features = {}
    if roll_right < 0.20 then features.right_angle = add_right_angle(corners, u[1], u[2]) end
    if roll_hairpin < 0.10 then features.hairpin = add_hairpin(corners, u[3], u[4]) end
    return corners, nil, hills, features
end

-- The minimap: the track's outline, from its headings, as a list of points
-- fitted into a w x h box. The few metres lost to rounding the segment
-- counts are spread over the lap so the outline closes.
local function make_map(segs, w, h)
    local pts, x, y, a = {}, 0, 0, 0
    for i = 1, #segs do
        pts[i] = { x, y }
        a = a + segs[i].dh
        x = x + math.cos(a) * SEG_M
        y = y + math.sin(a) * SEG_M
    end
    local ex, ey = x, y                     -- should be 0, 0
    local minx, miny, maxx, maxy = 1e9, 1e9, -1e9, -1e9
    for i, p in ipairs(pts) do
        local t = (i - 1) / #pts
        p[1], p[2] = p[1] - ex * t, -(p[2] - ey * t)       -- screen y grows down
        minx, maxx = math.min(minx, p[1]), math.max(maxx, p[1])
        miny, maxy = math.min(miny, p[2]), math.max(maxy, p[2])
    end
    local k = math.min((w - 6) / (maxx - minx), (h - 6) / (maxy - miny))
    local ox = (w - (maxx - minx) * k) / 2
    local oy = (h - (maxy - miny) * k) / 2
    for __, p in ipairs(pts) do
        p[1] = math.floor(ox + (p[1] - minx) * k)
        p[2] = math.floor(oy + (p[2] - miny) * k)
    end
    return pts
end

local function add_sprite(s, kind, offset, extra)
    local sp = { kind = kind, offset = offset }
    if extra then for k, v in pairs(extra) do sp[k] = v end end
    s.sprites[#s.sprites + 1] = sp
end

-- Scenery: the start line, pits and grandstand after it, kerbs and straw
-- bales on the outside of bends, trees further out, the bridge.
local function dress(segs, seed)
    math.randomseed(seed * 7 + 3)
    local n = #segs
    for i, s in ipairs(segs) do
        s.sprites = {}
        if i >= 4 and i <= 4 + math.floor(120 / SEG_M) and i % 3 == 0 then
            add_sprite(s, "stand", -2.6)
        end
        if i >= 6 and i <= 6 + math.floor(90 / SEG_M) and i % 4 == 0 then
            add_sprite(s, "pit", 2.5)
        end
        if s.arc and i % 5 == 0 then
            add_sprite(s, "bale", s.arc > 0 and 1.45 or -1.45, { hit = 0.3 })
        end
        if s.bridge and i % 2 == 0 then
            add_sprite(s, "parapet", -1.12)
            add_sprite(s, "parapet", 1.12)
        end
        if s.overpass then add_sprite(s, "deck", 0) end
        if not s.bridge and math.random() < 0.18 then
            local side = math.random(2) == 1 and -1 or 1
            add_sprite(s, "tree", side * (2.8 + math.random() * 4))
        end
    end
    segs[1].start = true
    segs[2].start = true
end

local function load_track(kind, seed)
    local corners, tags, hills, features = SHAPES[kind](seed)
    -- Heights first: in building order each straight is in one piece. After
    -- the turn to the start line, the one the line is on wraps round the end.
    local segs = build_segments(corners, tags)
    set_heights(segs, hills)
    segs = rotate_to_start(segs)
    dress(segs, seed or 0)
    for i, s in ipairs(segs) do
        s.index = i
        s.curve = -SEG * s.dh            -- a left turn (dh > 0) bends the road left
        s.y1 = s.y
        s.y2 = segs[i % #segs + 1].y
        s.dark = ((i - 1) // RUMBLE) % 2 == 1
    end
    track = {
        segs = segs, len = #segs * SEG, kind = kind, seed = seed,
        map = make_map(segs, 120, 84),
        name = kind == "generated" and generated_name(seed) or TRACK_NAMES[kind],
        features = features or {},
    }
    math.randomseed(math.floor(gfx.clock()))
end

-- ---- Driving ----------------------------------------------------------------------

local race = {}                 -- the car and the run (reset by start_race)

local function segment_at(z)
    local segs = track.segs
    return segs[(math.floor(z / SEG) % #segs) + 1]
end

-- The start: five red lights come on one by one, LIGHT_STEP apart; after a
-- short wait of its own they all go out, and that is the start.
local LIGHTS, LIGHT_STEP = 5, 0.8

-- Track limits: more than OFF_LIMIT seconds in a lap with the car wholly off
-- the road and the lap does not count (it cannot be the best lap, and a race
-- with such a lap goes in no score table). Corners cannot be cut here: the
-- distance only counts along the road. CHECKPOINTS split a lap into equal
-- parts; the last one is the line.
local OFF_LIMIT = 3
local CHECKPOINTS = 4
local GHOST_STEP = 0.1          -- seconds between a ghost's samples

-- Something for the sound to play (see the sound section): appended here,
-- taken by the sound each frame.
local pad_feel                  -- the controller's rumble for an event (set further down)

local function event(kind)
    race.events[#race.events + 1] = kind
    if pad_feel then pad_feel(kind) end
    if achieve and kind == "lap" then
        achieve.unlock("first_lap")
        achieve.progress("centurion", achieve.add_stat("laps"))
    elseif achieve and kind == "invalid" then
        achieve.unlock("off_track")
    end
end

-- A race is over: what it earns.
local function race_achievements()
    local a = achieve
    if not a then return end
    a.unlock("first_race")
    a.add_stat("races")
    local clean = true
    for i = 1, race.laps do
        if not race.lap_valid_list[i] then clean = false end
    end
    if clean then a.unlock("clean_race") end
    -- The ghost's time at the same checkpoint: the last is its finish.
    local g, n = race.ghost, #race.cp_times
    if g and g.cp[n] and race.total < g.cp[n] then a.unlock("beat_ghost") end
    if race.laps >= 15 then a.unlock("endurance") end
    if HAZARDS[race.hazards] == "Many" then a.unlock("storm") end
    local bit = ({ oval = 1, eight = 2, generated = 4 })[track.kind] or 0
    local seen = a.stat("tracks") | bit
    a.set_stat("tracks", seen)
    a.progress("grand_tour", (seen & 1) + (seen >> 1 & 1) + (seen >> 2 & 1))
end

local function update(dt)
    -- Before the start and after the finish the driver's keys do nothing:
    -- the car waits on the grid, or rolls to a stop past the line.
    local keys = race.phase == "racing" and race.keys or {}
    local pad = race.phase == "racing" and race.pad or nil     -- analog: steer, throttle, brake
    if race.phase == "finished" then keys = { down = race.speed > MAX_SPEED * 0.3 } end
    if race.phase == "countdown" then
        local lit = math.min(LIGHTS, math.floor(race.count / LIGHT_STEP) + 1)
        race.count = race.count + dt
        if race.count >= LIGHTS * LIGHT_STEP + race.hold then
            race.phase = "racing"
            race.go_until = race.time + 1.2
            event("go")
        elseif lit ~= race.lit then
            race.lit = lit
            event("light")
        end
    end
    if race.phase == "racing" then race.time = race.time + dt end

    local seg = segment_at(race.position + PLAYER_Z)
    local ratio = race.speed / MAX_SPEED

    race.position = (race.position + race.speed * dt) % track.len

    -- Checkpoints and laps. There is no reverse gear, so the distance
    -- covered only grows: a checkpoint is passed when it reaches the
    -- checkpoint's distance, a lap ends each time it passes the line again,
    -- and turning round cannot count. The moment of crossing is worked out
    -- within the frame, so times are not rounded to frames.
    local before = race.dist
    race.dist = race.dist + race.speed * dt
    while race.phase == "racing" do
        local lap_from = race.next_line - track.len
        local at = race.cp < CHECKPOINTS and lap_from + race.cp * track.len / CHECKPOINTS or race.next_line
        if race.dist < at then break end
        local t = race.time - dt * (race.dist - at) / (race.dist - before)
        local split = t - race.lap_start
        race.splits[race.cp] = split
        -- Against the ghost: its time at this same checkpoint.
        local n = #race.cp_times + 1
        race.cp_times[n] = t
        local g = race.ghost
        if g and g.cp[n] then
            race.ghost_flash = { gap = t - g.cp[n], until_t = race.time + 3 }
        end
        if race.cp < CHECKPOINTS then
            -- A split: compared with the best valid lap's at this checkpoint.
            local ref = race.best_splits and race.best_splits[race.cp]
            race.split_flash = { cp = race.cp, time = split, delta = ref and split - ref,
                                 valid = race.lap_valid, until_t = race.time + 3 }
            race.cp = race.cp + 1
            event("checkpoint")
        else
            local lap_time = split
            local n = #race.lap_times + 1
            race.lap_times[n] = lap_time
            race.lap_valid_list[n] = race.lap_valid
            local best = race.lap_valid and (not race.best or lap_time < race.best)
            if best then
                race.best = lap_time
                race.best_splits = race.splits
            end
            race.flash = { lap = n, time = lap_time, best = best, valid = race.lap_valid,
                           until_t = race.time + 4 }
            race.split_flash = nil
            race.lap_start = t
            race.next_line = race.next_line + track.len
            race.cp, race.splits = 1, {}
            race.off_time, race.lap_valid = 0, true
            event("lap")
            if n == race.laps then
                race.phase = "finished"
                race.total = t
                race_achievements()
            end
        end
    end

    -- Steering: slow when crawling, full from about a quarter speed. A bend
    -- pushes the car outwards with the square of the speed.
    -- On oil the tyres barely grip: little steering, the bends push twice as
    -- hard, and the car drifts on the way it was going.
    local grip = race.slide > 0 and 0.3 or 1
    local steer = dt * STEER * math.min(1, 0.25 + ratio * 1.5) * grip
    local want = 0
    if keys.left then want = want - 1 end
    if keys.right then want = want + 1 end
    if want == 0 and pad then want = pad.steer end
    race.x = race.x + steer * want
    race.x = race.x + dt * ratio * ratio * (seg.dh / SEG_M) * CENTRIFUGAL * (2 - grip)
    if race.slide > 0 then
        race.x = race.x + race.slide_dir * dt * 0.9 * ratio * (race.slide / 1.5)
        race.slide = math.max(0, race.slide - dt)
    end
    race.steer = race.steer + (want - race.steer) * math.min(1, dt * 8)

    -- The pedals: a key is all or nothing, a trigger by how far it is in.
    -- Part throttle pulls up to a lower speed, then the car holds it.
    local throttle = keys.up and 1 or (pad and pad.throttle or 0)
    local brake = keys.down and 1 or (pad and pad.brake or 0)
    if brake > 0 and not (keys.up and not keys.down) then
        race.speed = race.speed - BRAKE * brake * dt
    elseif throttle > 0 then
        race.speed = race.speed + math.max(-COAST, ACCEL * (throttle - ratio * ratio)) * dt
    else
        race.speed = race.speed - COAST * dt
    end
    local on_grass = math.abs(race.x) > 1.05
    if on_grass and race.speed > GRASS_MAX then
        race.speed = race.speed - GRASS_DRAG * dt
    end
    race.grass = on_grass
    race.x = math.max(-2.4, math.min(2.4, race.x))

    -- Track limits: time wholly off the road, this lap.
    if on_grass and race.phase == "racing" and race.speed > 0 then
        race.off_time = race.off_time + dt
        if race.lap_valid and race.off_time > OFF_LIMIT then
            race.lap_valid = false
            event("invalid")
        end
    end

    -- Straw bales and rocks stop the car, with a spin; a pothole jolts it;
    -- oil makes it slide. Each hit once: a bale or rock not again for a
    -- moment, a pothole or oil not again until the next lap.
    race.hit_cool = math.max(0, race.hit_cool - dt)
    for __, sp in ipairs(seg.sprites) do
        local near = sp.hit and math.abs(race.x - sp.offset) < sp.hit + 0.2
        local fresh = not sp.hit_at or race.dist - sp.hit_at > track.len / 2
        if near and (sp.kind == "bale" or sp.kind == "rock") then
            if race.hit_cool == 0 and race.speed > MAX_SPEED * 0.08 then
                race.speed = race.speed * 0.15
                race.spin = 1
                race.hit_cool = 0.4
                race.x = race.x - (sp.offset > race.x and 0.35 or -0.35)
                race.hits[sp.kind] = race.hits[sp.kind] + 1
                event("crash")
            end
        elseif near and fresh and sp.kind == "pothole" then
            sp.hit_at = race.dist
            race.speed = race.speed * 0.75
            race.jolt = 0.4
            race.hits.pothole = race.hits.pothole + 1
            event("thump")
        elseif near and fresh and sp.kind == "oil" and race.speed > MAX_SPEED * 0.1 then
            sp.hit_at = race.dist
            race.slide = 1.5
            race.slide_dir = race.steer > 0.1 and 1 or (race.steer < -0.1 and -1
                             or (math.random(2) == 1 and 1 or -1))
            race.hits.oil = race.hits.oil + 1
            event("slide")                      -- no sound of its own: the controller shivers
        end
    end
    race.jolt = math.max(0, race.jolt - dt)
    race.spin = math.max(0, race.spin - dt * 1.2)

    -- The trace for a ghost: ten samples a second of the race.
    if race.phase == "racing" then
        while race.time >= #race.trace_dist * GHOST_STEP do
            race.trace_dist[#race.trace_dist + 1] = race.dist
            race.trace_x[#race.trace_x + 1] = race.x
        end
    end
    race.speed = math.max(0, math.min(MAX_SPEED, race.speed))
    race.sky = race.sky + seg.curve * ratio * dt * 0.004
end

-- ---- Drawing the race -------------------------------------------------------------

local ROAD_COLORS = {
    light = { grass = 0x4E8C3A, road = 0x737373, line = 0xE8E8E8 },
    dark  = { grass = 0x457F33, road = 0x6C6C6C, line = 0xE8E8E8 },
}

local function project(cam_x, cam_y, cam_z)
    local scale = DEPTH / cam_z
    return W / 2 + scale * cam_x * W / 2,
           H / 2 - scale * cam_y * H / 2,
           scale * ROAD * W / 2,
           scale
end

local function mix(a, b, t)
    local r = ((a >> 16) & 255) + (((b >> 16) & 255) - ((a >> 16) & 255)) * t
    local g = ((a >> 8) & 255) + (((b >> 8) & 255) - ((a >> 8) & 255)) * t
    local bl = (a & 255) + ((b & 255) - (a & 255)) * t
    return (math.floor(r) << 16) | (math.floor(g) << 8) | math.floor(bl)
end

local function draw_sky()
    for i = 0, 7 do
        win:fill(0, i * (H // 16), W, H // 16 + 1, mix(C.sky_top, C.sky_low, i / 7))
    end
    win:fill(0, H // 2, W, H // 2, C.sky_low)
    -- Far hills that slide sideways in the bends.
    local shift = math.floor((race.sky % 1) * W)
    for i = -1, 3 do
        local x = i * 280 - shift % 280
        win:ellipse(x, H / 2 + 22, 200, 64, 0x7FA6C2)
        win:ellipse(x + 140, H / 2 + 26, 160, 46, 0x6E97B4)
    end
end

local function draw_segment(s, x1, y1, w1, x2, y2, w2)
    local c = ROAD_COLORS[s.dark and "dark" or "light"]
    win:fill(0, math.floor(y2), W, math.ceil(y1 - y2) + 1, c.grass)
    if s.arc then                               -- kerbs on the bends
        local kc = s.dark and C.kerb_red or C.kerb_white
        win:trapezoid(x1, y1, w1 * 1.16, x2, y2, w2 * 1.16, kc)
    end
    win:trapezoid(x1, y1, w1, x2, y2, w2, c.road)
    if s.start then                             -- the chequered line
        for k = -4, 3 do
            local col = ((k + (s.index % 2)) % 2 == 0) and 0xF0F0F0 or 0x202020
            local a1, a2 = x1 + w1 * (k + 0.5) / 4, x2 + w2 * (k + 0.5) / 4
            win:trapezoid(a1, y1, w1 / 8, a2, y2, w2 / 8, col)
        end
    elseif not s.arc and (s.index // RUMBLE) % 4 == 0 then   -- dashed centre line
        win:trapezoid(x1, y1, w1 * 0.02, x2, y2, w2 * 0.02, c.line)
    end
    -- White edge lines.
    win:trapezoid(x1 - w1 * 0.96, y1, w1 * 0.02, x2 - w2 * 0.96, y2, w2 * 0.02, c.line)
    win:trapezoid(x1 + w1 * 0.96, y1, w1 * 0.02, x2 + w2 * 0.96, y2, w2 * 0.02, c.line)
end

-- Sprites: k = pixels per world unit there; (x, y) = the bottom centre.
local SPRITES = {}

function SPRITES.tree(x, y, k)
    win:fill(math.floor(x - 50 * k), math.floor(y - 900 * k), math.ceil(100 * k), math.ceil(900 * k), 0x6B4A2B)
    win:ellipse(x, y - 1500 * k, 520 * k, 700 * k, 0x2F6B2A)
    win:ellipse(x - 140 * k, y - 1700 * k, 280 * k, 340 * k, 0x3B7D33)
end

function SPRITES.bale(x, y, k)
    win:fill(math.floor(x - 260 * k), math.floor(y - 260 * k), math.ceil(520 * k), math.ceil(260 * k), 0xD9B85C)
    win:fill(math.floor(x - 260 * k), math.floor(y - 140 * k), math.ceil(520 * k), math.max(1, math.ceil(16 * k)), 0xA88A3A)
end

function SPRITES.stand(x, y, k)                 -- a grandstand, its back to the track's left
    win:fill(math.floor(x - 900 * k), math.floor(y - 1500 * k), math.ceil(1800 * k), math.ceil(1500 * k), 0x5A4632)
    for r = 0, 3 do
        local ry = math.floor(y - (1350 - r * 300) * k)
        for c = 0, 5 do
            win:fill(math.floor(x - 850 * k + c * 290 * k), ry, math.ceil(200 * k), math.max(1, math.ceil(120 * k)),
                     (c + r) % 3 == 0 and 0xD9C27A or 0xB04A3A)
        end
    end
    win:fill(math.floor(x - 1000 * k), math.floor(y - 1700 * k), math.ceil(2000 * k), math.ceil(200 * k), 0xEDEDED)
end

function SPRITES.pit(x, y, k)                   -- a pit garage
    win:fill(math.floor(x - 700 * k), math.floor(y - 900 * k), math.ceil(1400 * k), math.ceil(900 * k), 0xD8D2C4)
    win:fill(math.floor(x - 560 * k), math.floor(y - 700 * k), math.ceil(1120 * k), math.ceil(700 * k), 0x3A3A3A)
    win:fill(math.floor(x - 760 * k), math.floor(y - 1000 * k), math.ceil(1520 * k), math.ceil(120 * k), 0x2E5C8A)
end

function SPRITES.parapet(x, y, k)
    win:fill(math.floor(x - 120 * k), math.floor(y - 420 * k), math.ceil(240 * k), math.ceil(420 * k), 0x9A948A)
end

-- The bridge seen from beneath: its deck across the road above, on pillars.
function SPRITES.deck(x, y, k)
    local top = BRIDGE_H
    win:fill(math.floor(x - 3200 * k), math.floor(y - (top + 500) * k), math.ceil(6400 * k), math.ceil(500 * k), 0x8A847A)
    win:fill(math.floor(x - 3200 * k), math.floor(y - (top + 560) * k), math.ceil(6400 * k), math.ceil(60 * k), 0x6A645A)
    for __, px in ipairs({ -1.5, 1.5 }) do
        win:fill(math.floor(x + px * ROAD * k - 150 * k), math.floor(y - top * k), math.ceil(300 * k), math.ceil(top * k), 0x7A746A)
    end
end

-- Road hazards, flat on the road (except the rock).
function SPRITES.oil(x, y, k)
    win:ellipse(x, y - 30 * k, 340 * k, 70 * k, 0x1C1C22)
    win:ellipse(x - 90 * k, y - 46 * k, 120 * k, 18 * k, 0x3E4458)
end

function SPRITES.pothole(x, y, k)
    win:ellipse(x, y - 30 * k, 270 * k, 62 * k, 0x8C8C8C)
    win:ellipse(x, y - 26 * k, 215 * k, 44 * k, 0x262626)
end

function SPRITES.rock(x, y, k)
    win:ellipse(x, y - 150 * k, 230 * k, 160 * k, 0x77716B)
    win:ellipse(x - 70 * k, y - 210 * k, 100 * k, 62 * k, 0x9A948E)
end

-- ---- Settings: volumes and keys ---------------------------------------------------
-- The game's own volumes (0..100: the master, the menu music, the sound
-- effects of a race) and the race keys, two for each action (a main one and
-- an alternate). They are kept in $LOCALAPPDATA/leptgp/settings (or
-- ~/.config/leptgp/settings), key=value lines:
--
--   master=80
--   key.up=0x148,0x11          main and alternate key; "-" for an empty one
--
-- A key is known by its scancode, plus 0x100 for the "extended" keys (the
-- arrows, Home, End, ... are extended: the keypad's are not).

local has_sys, sys = pcall(require, "sys")

-- The folder for the scores, ghosts and settings; nil when there is none.
local data_dir_path = nil
local function data_dir()
    if data_dir_path == nil then
        data_dir_path = false
        local base = os.getenv("LOCALAPPDATA")
        if not base or base == "" then
            local home = os.getenv("HOME")
            if (not home or home == "") and has_sys then home = sys.home() end
            if home and home ~= "" then base = home .. "/.config" end
        end
        if base and has_sys then
            sys.mkdir(base)                             -- fine if it is there already
            sys.mkdir(base .. "/leptgp")
            data_dir_path = base .. "/leptgp"
        end
    end
    return data_dir_path or nil
end

-- A whole file, the safe way: it takes the old one's place when it is complete.
local function write_file(path, data)
    if not path then return false end
    if has_sys and sys.savefile then return (sys.savefile(path, data)) == true end
    local f = io.open(path .. ".new", "wb")     -- (another system's Lua)
    if not f then return false end
    local ok = f:write(data)
    ok = f:close() and ok
    if ok and os.rename(path .. ".new", path) then return true end
    os.remove(path .. ".new")
    return false
end

local VOLUME_DEFAULTS = { master = 100, music = 70, sfx = 100 }
local settings = { master = 100, music = 70, sfx = 100 }

-- The actions, in the order the settings screen lists them.
local ACTIONS = {
    { id = "up",      label = _("Throttle") },
    { id = "down",    label = _("Brake") },
    { id = "left",    label = _("Steer left") },
    { id = "right",   label = _("Steer right") },
    { id = "pause",   label = _("Pause") },
    { id = "restart", label = _("Restart") },
    { id = "ghost",   label = _("Ghost") },
}
local DRIVING = { up = true, down = true, left = true, right = true }   -- never without a key
local BIND_DEFAULTS = {
    up = { 0x148, 0x11 }, down = { 0x150, 0x1F }, left = { 0x14B, 0x1E }, right = { 0x14D, 0x20 },
    pause = { 0x19 }, restart = { 0x13 }, ghost = { 0x22 },
}
local BIND = {}                 -- action -> { [1] = main key, [2] = alternate key }
local BOUND = {}                -- key -> action

-- Keys that cannot be bound: Esc and Enter run the menus and the race's
-- questions, and Super belongs to the desktop.
local UNBINDABLE = { [0x01] = true, [0x1C] = true, [0x11C] = true, [0x15B] = true, [0x15C] = true }

local function key_id(e)
    return e.scancode + (e.extended and 0x100 or 0)
end

-- The names of keys, for the screen: set-1 scancodes.
local KEY_NAMES = {
    -- TRANSLATORS: key names, as printed on a keyboard of your language.
    [0x0E] = _("Backspace"), [0x0F] = _("Tab"), [0x1D] = _("Ctrl"), [0x2A] = _("Shift"),
    [0x36] = _("Right Shift"), [0x37] = "KP *", [0x38] = _("Alt"), [0x39] = _("Space"),
    [0x3A] = _("Caps Lock"), [0x45] = _("Num Lock"), [0x46] = _("Scroll Lock"),
    [0x47] = "KP 7", [0x48] = "KP 8", [0x49] = "KP 9", [0x4A] = "KP -",
    [0x4B] = "KP 4", [0x4C] = "KP 5", [0x4D] = "KP 6", [0x4E] = "KP +",
    [0x4F] = "KP 1", [0x50] = "KP 2", [0x51] = "KP 3", [0x52] = "KP 0", [0x53] = "KP .",
    [0x57] = "F11", [0x58] = "F12",
    [0x11D] = _("Right Ctrl"), [0x135] = "KP /", [0x138] = _("Alt Gr"),
    [0x147] = _("Home"), [0x148] = _("Up"), [0x149] = _("PgUp"), [0x14B] = _("Left"),
    [0x14D] = _("Right"), [0x14F] = _("End"), [0x150] = _("Down"), [0x151] = _("PgDn"),
    [0x152] = _("Insert"), [0x153] = _("Delete"),
}
for i = 1, 10 do KEY_NAMES[0x3A + i] = "F" .. i end
for first, chars in pairs({ [0x02] = "1234567890-=", [0x10] = "QWERTYUIOP[]",
                            [0x1E] = "ASDFGHJKL;'`", [0x2B] = "\\ZXCVBNM,./" }) do
    for i = 1, #chars do KEY_NAMES[first + i - 1] = chars:sub(i, i) end
end

local function key_name(id)
    if not id then return "--" end
    return KEY_NAMES[id] or string.format(_("key 0x%X"), id)
end

local function rebuild_bound()
    BOUND = {}
    for __, a in ipairs(ACTIONS) do
        for slot = 1, 2 do
            local id = BIND[a.id][slot]
            if id then BOUND[id] = a.id end
        end
    end
end

local function reset_bindings()
    for __, a in ipairs(ACTIONS) do
        local d = BIND_DEFAULTS[a.id]
        BIND[a.id] = { d[1], d[2] }
    end
    rebuild_bound()
end

-- The action a key event stands for, or nil. The keypad's arrows (with Num
-- Lock off) do what the arrow keys do, as they always did.
local KEYPAD_TWIN = { [0x48] = true, [0x50] = true, [0x4B] = true, [0x4D] = true }
local function action_for(e)
    local id = key_id(e)
    local a = BOUND[id]
    if not a and not e.extended and KEYPAD_TWIN[e.scancode] then a = BOUND[id + 0x100] end
    return a
end

-- The first key bound to an action, by name ("" when it has none).
local function bound_name(action)
    local b = BIND[action]
    local id = b[1] or b[2]
    return id and key_name(id) or ""
end

local function settings_path()
    local dir = data_dir()
    return dir and dir .. "/settings"
end

local function save_settings()
    local out = { "# LeptOS GP settings 1" }
    for __, k in ipairs({ "master", "music", "sfx" }) do out[#out + 1] = k .. "=" .. settings[k] end
    for __, a in ipairs(ACTIONS) do
        local b = BIND[a.id]
        local function slot(id) return id and string.format("0x%X", id) or "-" end
        out[#out + 1] = string.format("key.%s=%s,%s", a.id, slot(b[1]), slot(b[2]))
    end
    return write_file(settings_path(), table.concat(out, "\n") .. "\n")
end

local function load_settings()
    for k, v in pairs(VOLUME_DEFAULTS) do settings[k] = v end
    reset_bindings()
    local path = settings_path()
    local f = path and io.open(path, "r")
    if not f then return end
    for line in f:lines() do
        local k, v = line:match("^%s*([%w%.]+)%s*=%s*(.-)%s*$")
        if k and VOLUME_DEFAULTS[k] then
            local n = tonumber(v)
            if n then settings[k] = math.max(0, math.min(100, math.floor(n / 5 + 0.5) * 5)) end
        elseif k and k:match("^key%.") and BIND[k:sub(5)] then
            local slots = {}
            local i = 1
            for part in (v .. ","):gmatch("([^,]*),") do
                local id = part ~= "-" and tonumber(part) or nil
                if id and not UNBINDABLE[id] and i <= 2 then slots[i] = id end
                i = i + 1
            end
            BIND[k:sub(5)] = { slots[1], slots[2] }
        end
    end
    f:close()
    -- A key serves one slot only: the first one in the list keeps it.
    local seen = {}
    for __, a in ipairs(ACTIONS) do
        for slot = 1, 2 do
            local id = BIND[a.id][slot]
            if id and seen[id] then BIND[a.id][slot] = nil elseif id then seen[id] = true end
        end
    end
    -- Driving with no key at all is not possible: its defaults come back,
    -- those no other action has taken.
    for __, a in ipairs(ACTIONS) do
        local b = BIND[a.id]
        if DRIVING[a.id] and not b[1] and not b[2] then
            local d = BIND_DEFAULTS[a.id]
            for slot = 1, 2 do
                if d[slot] and not seen[d[slot]] then b[slot] = d[slot]; seen[d[slot]] = true end
            end
        end
    end
    rebuild_bound()
end

-- Bind a key to an action's slot. The key leaves any other slot it had.
-- Returns nil and why not, or true and what moved.
local function action_label(action)
    for __, a in ipairs(ACTIONS) do if a.id == action then return a.label end end
    return action
end

local function bind_key(action, slot, id)
    if UNBINDABLE[id] then return nil, string.format(_("%s cannot be bound"), key_name(id)) end
    local note
    local from = BOUND[id]
    if from and not (from == action and BIND[action][slot] == id) then
        local b = BIND[from]
        local left = (b[1] and b[1] ~= id and 1 or 0) + (b[2] and b[2] ~= id and 1 or 0)
        if DRIVING[from] and left == 0 and from ~= action then
            return nil, string.format(_("%s is the only key for %s"), key_name(id), action_label(from))
        end
        for k = 1, 2 do if b[k] == id then b[k] = nil end end
        if from ~= action then
            note = string.format(_("%s moved from %s"), key_name(id), action_label(from))
        end
    end
    BIND[action][slot] = id
    rebuild_bound()
    save_settings()
    return true, note
end

local function clear_key(action, slot)
    local b = BIND[action]
    if not b[slot] then return true end
    if DRIVING[action] and not b[3 - slot] then return nil, _("it needs a key") end
    b[slot] = nil
    rebuild_bound()
    save_settings()
    return true
end

load_settings()

-- Where the settings screen is (see draw_settings).
local settings_view = { sel = 2, slot = 1, capture = false, top = 1 }

-- 1st, 2nd, 3rd, 4th ... 11th, 12th, 13th ... 21st. A translation picks its
-- own form for each English ending ("%d." in Hungarian and German), and one
-- of its own for 1 (French "1er" but "21e").
local function ordinal(n)
    if n == 1 then
        -- TRANSLATORS: the place 1, as in "1st place!".
        return _("1st")
    end
    local i = (n % 100 >= 11 and n % 100 <= 13) and 4 or n % 10
    -- TRANSLATORS: places ending like 21st, 2nd, 3rd and 4th (%d is the number).
    local fmt = ({ _("%dst"), _("%dnd"), _("%drd") })[i] or _("%dth")
    return string.format(fmt, n)
end

local function fmt_time(ms)
    if not ms then return "--:--.--" end
    local cs = math.floor(ms / 10 + 0.5)
    return string.format("%d:%02d.%02d", cs // 6000, (cs // 100) % 60, cs % 100)
end

local function draw_map()
    local mx, my = W - 128, 8
    win:fill(mx, my, 120, 84, 0x14202B)
    local pts = track.map
    for i = 1, #pts, 3 do
        win:fill(mx + pts[i][1], my + pts[i][2], 2, 2, 0xB8C4CF)
    end
    win:fill(mx + pts[1][1] - 1, my + pts[1][2] - 3, 3, 7, 0xF0F0F0)       -- the start line
    local seg = segment_at(race.position + PLAYER_Z)
    local p = pts[seg.index]
    win:fill(mx + p[1] - 2, my + p[2] - 2, 5, 5, C.kerb_red)
end

-- The start lights: a gantry of five, lit one by one, then all out and GO.
local function draw_lights()
    local r = 14
    local gw = LIGHTS * (2 * r + 10) + 10
    -- below the timing panel at the top middle
    local gy = 8 + line_height("menu") + line_height("big") + 2 * line_height("small") + 14 + 10
    local gx = (W - gw) // 2
    if race.phase == "countdown" then
        win:fill(gx, gy, gw, 2 * r + 20, 0x14202B)
        local lit = math.min(LIGHTS, math.floor(race.count / LIGHT_STEP) + 1)
        for i = 1, LIGHTS do
            local cx = gx + 10 + r + (i - 1) * (2 * r + 10)
            win:ellipse(cx, gy + r + 10, r, r, i <= lit and 0xE8261C or 0x3A2422)
        end
    elseif race.go_until and race.time < race.go_until then
        centred(gy, _("GO!"), 0x5CD65C, "title")
    end
end

-- The results, once the last lap is done.
local function draw_results()
    local menu_h, small_h = line_height("menu"), line_height("small")
    local n = #race.lap_times
    local cols = n > 8 and 2 or 1
    local rows = math.ceil(n / cols)
    local bw = cols == 2 and 420 or 300
    local bh = menu_h * 3 + rows * small_h + small_h + 40 + menu_h + 6
    local bx, by = (W - bw) // 2, math.max(8, (H - bh) // 2)
    win:fill(bx, by, bw, bh, 0x14202B)
    win:fill(bx, by, bw, 3, C.gold)
    local y = by + 10
    local finished = _("Finished")
    text(bx + (bw - text_width(finished, "big")) // 2, y, finished, C.gold, "big")
    y = y + line_height("big") + 4
    local function row(label, value, color)
        text(bx + 20, y, label, C.dim, "menu")
        text(bx + bw - 20 - text_width(value, "menu"), y, value, color or C.text, "menu")
        y = y + menu_h
    end
    row(_("Total"), fmt_time(race.total * 1000), C.gold)
    row(_("Best lap"), race.best and fmt_time(race.best * 1000) or _("no valid lap"))
    y = y + 4
    for i, t in ipairs(race.lap_times) do
        local c = (i - 1) // rows
        local ry = y + ((i - 1) % rows) * small_h
        local x = bx + 20 + c * (bw - 40) // 2
        local valid = race.lap_valid_list[i]
        local color = not valid and 0x6E7C8A or (t == race.best and C.gold or C.text)
        text(x, ry, string.format(_("lap %d"), i), C.dim, "small")
        text(x + 70, ry, fmt_time(t * 1000) .. (valid and "" or "  x"), color, "small")
    end
    y = y + rows * small_h + 6
    -- The score table: a name to type, or why the time is not in it.
    local hint = _("Enter menu    R race again")
    if race.entry then
        local label = string.format(_("%s place!  Name: "), ordinal(race.entry.place))
        local lw = text(bx + 20, y, label, C.gold, "menu")
        local cursor = math.floor(gfx.clock() / 400) % 2 == 0 and "_" or ""
        text(bx + 20 + lw, y, race.entry.name .. cursor, C.text, "menu")
        hint = _("type your name    Enter keep    Esc skip")
    elseif race.score_note then
        text(bx + (bw - text_width(race.score_note, "menu")) // 2, y, race.score_note, C.dim, "menu")
    end
    y = y + menu_h + 6
    text(bx + (bw - text_width(hint, "small")) // 2, y, hint, C.text, "small")
end

local function draw_hud()
    local big_h, small_h = line_height("big"), line_height("small")
    win:fill(8, 8, 200, big_h + small_h + 18, 0x14202B)
    local kmh = tostring(math.floor(race.speed * KMH + 0.5))
    local w = text(16, 12, kmh, C.gold, "big")
    text(22 + w, 12 + big_h - small_h - 4, "km/h", C.text, "small")
    text(16, 16 + big_h, track.name, C.dim, "small")

    -- Timing, top middle: the lap, its time, the total and the best lap;
    -- for a few seconds after the line, the lap just done.
    local tw = 230
    local tx = (W - tw) // 2
    local menu_h = line_height("menu")
    win:fill(tx, 8, tw, menu_h + big_h + 2 * small_h + 14, 0x14202B)
    local lap = math.min(#race.lap_times + 1, race.laps)
    local label = string.format(_("lap %d / %d"), lap, race.laps)
    text(tx + (tw - text_width(label, "menu")) // 2, 10, label, C.text, "menu")
    local now = race.phase == "finished" and race.lap_times[#race.lap_times] or (race.time - race.lap_start)
    if race.phase == "countdown" then now = 0 end
    local s = fmt_time(now * 1000)
    text(tx + (tw - text_width(s, "big")) // 2, 10 + menu_h, s, C.gold, "big")
    -- The line under it: the lap just done, or a split for a few seconds;
    -- otherwise the total and the best lap.
    local info, info_color
    local fl, sf = race.flash, race.split_flash
    if sf and race.time < sf.until_t and race.phase ~= "finished" then
        info = string.format("S%d  %s", sf.cp, fmt_time(sf.time * 1000))
        info_color = C.text
        if sf.delta and sf.valid then
            info = info .. string.format("  %s%.2f", sf.delta < 0 and "-" or "+", math.abs(sf.delta))
            info_color = sf.delta < 0 and 0x5CD65C or 0xE8554A
        end
    elseif fl and race.time < fl.until_t and race.phase ~= "finished" then
        info = string.format(_("lap %d  %s"), fl.lap, fmt_time(fl.time * 1000))
               .. (not fl.valid and "  " .. _("invalid") or (fl.best and "  " .. _("best") or ""))
        info_color = not fl.valid and 0xE8554A or (fl.best and C.gold or C.dim)
    else
        info = string.format(_("total %s   best %s"), fmt_time(race.time * 1000),
                             race.best and fmt_time(race.best * 1000) or "--")
        info_color = C.dim
    end
    text(tx + (tw - text_width(info, "small")) // 2, 12 + menu_h + big_h, info, info_color, "small")
    -- Track limits: how long off the road this lap, once it starts to count.
    local limits
    if race.phase == "racing" and not race.lap_valid then
        limits, info_color = _("lap invalid: off the road"), 0xE8554A
    elseif race.phase == "racing" and race.off_time > 0.3 then
        limits, info_color = string.format(_("off the road %.1f / %d s"), race.off_time, OFF_LIMIT), 0xE8B04A
    end
    local gf = race.ghost_flash
    if not limits and gf and race.time < gf.until_t then
        limits = string.format(_("ghost %s%.2f"), gf.gap < 0 and "-" or "+", math.abs(gf.gap))
        info_color = gf.gap < 0 and 0x5CD65C or 0xE8554A
    end
    if limits then
        text(tx + (tw - text_width(limits, "small")) // 2, 12 + menu_h + big_h + small_h, limits,
             info_color, "small")
    end

    draw_map()
    draw_lights()
    if race.phase == "finished" then draw_results() end
    if race.confirm then
        local m = _("Leave the race?   Enter yes   Esc no")
        local mw = text_width(m, "menu") + 40
        win:fill((W - mw) // 2, H // 2 - 30, mw, line_height("menu") + 20, 0x14202B)
        centred(H // 2 - 20, m, C.text, "menu")
    elseif race.paused then
        centred(H // 2 - 40, _("PAUSED"), C.gold, "big")
    end
    local hint = _("Esc menu")
    for __, a in ipairs({ { "pause", _("pause") }, { "restart", _("restart") }, { "ghost", _("ghost") } }) do
        local k = bound_name(a[1])
        if k ~= "" and (a[1] ~= "ghost" or race.ghost) then hint = hint .. "    " .. k .. " " .. a[2] end
    end
    text(10, H - small_h - 6, hint, C.text, "small")
end

local PLAYER_CAR, PLAYER_K = 1, 1

-- The ghost's segment and a sprite for it (appended to that segment's
-- sprites; render takes it off again), or nil when there is none to show.
local function ghost_place()
    local g = race.ghost
    if not g or not ghost_shown or race.phase == "countdown" then return nil end
    local f = race.time / GHOST_STEP + 1
    local i = math.floor(f)
    if i >= #g.dist then return nil end            -- it has finished
    f = f - i
    local dist = g.dist[i] + (g.dist[i + 1] - g.dist[i]) * f
    local x = g.x[i] + (g.x[i + 1] - g.x[i]) * f
    local pos = (race.start_pos + dist + PLAYER_Z) % track.len
    local seg = segment_at(pos)
    local sp = { kind = "ghost", offset = x, frac = (pos % SEG) / SEG }
    seg.sprites[#seg.sprites + 1] = sp
    return seg, sp
end

local function render()
    draw_sky()
    local segs = track.segs
    local base = segment_at(race.position)
    local base_pct = (race.position % SEG) / SEG
    local pseg = segment_at(race.position + PLAYER_Z)
    local pp = ((race.position + PLAYER_Z) % SEG) / SEG
    local player_y = pseg.y1 + (pseg.y2 - pseg.y1) * pp
    local cam_y = player_y + CAM_H
    local cam_x = race.x * ROAD

    -- The player's car is PLAYER_CAR big where the road's scale is
    -- PLAYER_K; the ghost is sized from that.
    PLAYER_CAR = 0.8 * H / 400
    PLAYER_K = DEPTH / PLAYER_Z * W / 2

    local maxy = H
    local x, dx = 0, -(base.curve * base_pct)
    local visible = {}
    for n = 0, DRAW - 1 do
        local s = segs[(base.index - 1 + n) % #segs + 1]
        local loop = (s.index < base.index) and track.len or 0
        local z1 = (s.index - 1) * SEG + loop - race.position
        local z2 = z1 + SEG
        if z1 > 1 then
            s.x1, s.sy1, s.w1, s.scale = project(x - cam_x, s.y1 - cam_y, z1)
            s.x2, s.sy2, s.w2 = project(x + dx - cam_x, s.y2 - cam_y, z2)
            s.clip = maxy
            visible[#visible + 1] = s
            if s.sy2 < s.sy1 and s.sy2 < maxy then
                local y1, x1, w1 = s.sy1, s.x1, s.w1
                if y1 > maxy then
                    local t = (maxy - s.sy2) / (s.sy1 - s.sy2)
                    x1 = s.x2 + (s.x1 - s.x2) * t
                    w1 = s.w2 + (s.w1 - s.w2) * t
                    y1 = maxy
                end
                draw_segment(s, x1, y1, w1, s.x2, s.sy2, s.w2)
                maxy = s.sy2
            end
        end
        x = x + dx
        dx = dx + s.curve
    end

    -- The ghost: where it was at this moment of its race, put among the
    -- sprites of its segment (so it is drawn in depth order), part of the
    -- way along it.
    local gseg, gsp = ghost_place()

    for i = #visible, 1, -1 do
        local s = visible[i]
        if #s.sprites > 0 and s.clip > 0 then
            win:clip(0, 0, W, math.floor(s.clip))
            local k = s.scale * W / 2
            for __, sp in ipairs(s.sprites) do
                if sp == gsp then
                    -- Between the segment's near and far edges, so it
                    -- glides instead of jumping a segment at a time.
                    local f = sp.frac
                    local k2 = k * s.w2 / s.w1
                    local kf = k + (k2 - k) * f
                    local sx = s.x1 + (s.x2 - s.x1) * f + kf * sp.offset * ROAD
                    car(sx, s.sy1 + (s.sy2 - s.sy1) * f, kf * PLAYER_CAR / PLAYER_K, GHOST_PAL, 0)
                else
                    local sx = s.x1 + k * sp.offset * ROAD
                    if sx > -600 and sx < W + 600 then
                        SPRITES[sp.kind](sx, s.sy1, k, sp)
                    end
                end
            end
        end
    end
    win:clip()
    if gsp then table.remove(gseg.sprites) end

    -- The car: a little shake on the grass, a wobble while it spins.
    local shake = race.grass and race.speed > 0 and math.random(-1, 1) or 0
    if race.jolt > 0 then shake = shake + math.floor(math.sin(race.jolt * 60) * 6 * race.jolt / 0.4) end
    local wobble = race.spin > 0 and math.sin(race.spin * 25) * race.spin or 0
    car(W // 2 + math.floor(wobble * 30 * H / 400), H - 6 + shake, PLAYER_CAR, nil,
        race.steer + wobble)
    draw_hud()
    win:show()
end

-- A new race: the car on the grid, GRID segments before the line; the
-- first lap ends when the line comes round again.
local GRID = 3

-- Road hazards: oil (40%), potholes (40%) and rocks (20%), about one every
-- 400 m (level 2, "Some") or 200 m (level 3, "Many"). Where they go is fixed
-- by the track and the level, so a track always has the same ones; none in
-- the first 200 m after the line or on the bridge.
local function place_hazards(level)
    local segs = track.segs
    for __, s in ipairs(segs) do
        for i = #s.sprites, 1, -1 do
            if s.sprites[i].hazard then table.remove(s.sprites, i) end
        end
    end
    if level <= 1 then return end
    local base = track.seed or (track.kind == "oval" and 1 or 2)
    math.randomseed(base * 13 + level)
    local n = #segs
    local count = math.floor(n * SEG_M / (level == 3 and 200 or 400))
    local skip = math.floor(200 / SEG_M)
    for __ = 1, count do
        local i = math.random(skip, n)
        local s = segs[i]
        if not s.bridge then
            local r = math.random()
            local kind = r < 0.4 and "oil" or (r < 0.8 and "pothole" or "rock")
            add_sprite(s, kind, (math.random() * 2 - 1) * 0.7,
                       { hazard = true, hit = kind == "rock" and 0.15 or 0.2 })
        end
    end
    math.randomseed(math.floor(gfx.clock()))
end

local ghost_for                  -- the ghost for a race (set in the ghost section)

local function start_race(kind, seed, laps, hazards)
    if not track or track.kind ~= kind or track.seed ~= seed then
        load_track(kind, seed)
    end
    hazards = hazards or 1
    place_hazards(hazards)
    race = { position = (track.len - PLAYER_Z - GRID * SEG) % track.len,
             speed = 0, x = -0.3, steer = 0, keys = {}, down = {}, spin = 0,
             sky = 0, grass = false, paused = false, confirm = false,
             laps = laps, hazards = hazards, phase = "countdown", count = 0, lit = 0,
             hold = 0.4 + math.random() * 1.2,     -- lights out: not quite predictable
             time = 0, dist = 0, next_line = GRID * SEG + track.len,
             lap_start = 0, lap_times = {}, lap_valid_list = {}, best = nil, total = nil,
             flash = nil, split_flash = nil,
             cp = 1, splits = {}, best_splits = nil,          -- checkpoints
             off_time = 0, lap_valid = true,                  -- track limits
             slide = 0, slide_dir = 0, jolt = 0, hit_cool = 0, -- hazards
             hits = { bale = 0, rock = 0, pothole = 0, oil = 0 },
             events = {},
             cp_times = {}, trace_dist = {}, trace_x = {},    -- for a ghost
             ghost = nil, ghost_flash = nil }
    race.start_pos = race.position
    race.ghost = ghost_for and ghost_for(kind, seed, laps, hazards)
end

-- ---- The menu state --------------------------------------------------------------

local menu = {
    track = 1,                          -- index into TRACKS
    laps = 1,                           -- index into LAPS
    seed = 1960,                        -- the generated track's number
    hazards = 1,                        -- index into HAZARDS
    item = 1,                           -- 1 track, 2 laps, 3 hazards, 4 race, 5 scores, 6 settings, 7 quit
    message = nil, message_until = 0,
}
local ITEMS = 7

local function say(text)
    menu.message = text
    menu.message_until = gfx.clock() + 2500
end

local function track_label()
    local t = TRACKS[menu.track]
    if t == "generated" then
        return generated_name(menu.seed, "  ")
    end
    return TRACK_NAMES[t]
end

local function draw_menu_background()
    -- Sky, a band of grandstand, the grass and a stretch of road towards the
    -- horizon with red and white kerbs.
    local hz = math.floor(H * 0.44)                     -- the horizon
    local rw = math.floor(W * 0.52)                     -- the road's half-width at the bottom
    for i = 0, 7 do
        local t = i / 7
        local function mix(a, b)
            local r = ((a >> 16) & 255) * (1 - t) + ((b >> 16) & 255) * t
            local g = ((a >> 8) & 255) * (1 - t) + ((b >> 8) & 255) * t
            local bl = (a & 255) * (1 - t) + (b & 255) * t
            return (math.floor(r) << 16) | (math.floor(g) << 8) | math.floor(bl)
        end
        win:fill(0, math.floor(i * hz / 8), W, hz // 8 + 1, mix(C.sky_top, C.sky_low))
    end
    win:fill(0, hz - 26, W, 26, 0x5A4632)               -- the grandstand
    for x = 0, W, 16 do
        win:fill(x, hz - 24, 10, 8, (x // 16) % 3 == 0 and 0xD9C27A or 0x8C7A5A)
    end
    win:fill(0, hz, W, H - hz, C.grass)
    win:trapezoid(W // 2, hz, 18, W // 2, H, rw, C.road)
    for i = 0, 11 do                                    -- kerbs, nearer = taller
        local y1 = hz + (H - hz) * (i / 12) ^ 2
        local y2 = hz + (H - hz) * ((i + 1) / 12) ^ 2
        local hw1 = 18 + (rw - 18) * (y1 - hz) / (H - hz)
        local hw2 = 18 + (rw - 18) * (y2 - hz) / (H - hz)
        local c = i % 2 == 0 and C.kerb_red or C.kerb_white
        win:trapezoid(W // 2 - math.floor(hw1), math.floor(y1), hw1 * 0.06,
                      W // 2 - math.floor(hw2), math.floor(y2), hw2 * 0.06, c)
        win:trapezoid(W // 2 + math.floor(hw1), math.floor(y1), hw1 * 0.06,
                      W // 2 + math.floor(hw2), math.floor(y2), hw2 * 0.06, c)
    end
end

local function draw_menu()
    draw_menu_background()
    local title_h = line_height("title")
    shadowed((W - text_width("LeptOS GP", "title")) // 2, 8, "LeptOS GP", C.gold, "title")
    centred(8 + title_h, _("a 1960s grand prix time trial"), C.text, "small")

    -- The panel with the choices: one row a line of the menu font.
    local row_h = math.max(29, line_height("menu") + 6)
    local pw, ph = 360, ITEMS * row_h + 12
    local px, py = (W - pw) // 2, math.max(math.floor(H * 0.205), 14 + title_h + line_height("small"))
    win:fill(px, py, pw, ph, C.panel)
    local rows = {
        { _("Track"), track_label() },
        { _("Laps"), tostring(LAPS[menu.laps]) },
        { _("Hazards"), HAZARD_TEXT[HAZARDS[menu.hazards]] },
        { _("Race"), nil },
        { _("Score table"), nil },
        { _("Settings"), nil },
        { _("Quit"), nil },
    }
    for i, r in ipairs(rows) do
        local y = py + 6 + (i - 1) * row_h
        local on = i == menu.item
        if on then win:fill(px + 4, y, pw - 8, row_h - 2, 0x3A6EA5) end
        local color = on and C.text or C.dim
        local ty = y + (row_h - 2 - line_height("menu")) // 2
        if r[2] then
            text(px + 14, ty, r[1], color, "menu")
            local v = (on and "< " or "") .. r[2] .. (on and " >" or "")
            text(px + pw - 14 - text_width(v, "menu"), ty, v, color, "menu")
        else
            text(px + (pw - text_width(r[1], "menu")) // 2, ty, r[1], color, "menu")
        end
    end

    car(W // 2, H - 6, 1.35 * H / 400, nil, 0)

    local hint
    if menu.message and gfx.clock() < menu.message_until then
        hint = menu.message
    elseif menu.item == 1 and TRACKS[menu.track] == "generated" then
        hint = _("digits: track number   N: a new random one")
    else
        hint = _("Up/Down choose   Left/Right change   Enter start   Esc quit")
    end
    local small_h = line_height("small")
    win:fill(0, py + ph + 6, W, small_h + 6, 0x14202B)
    centred(py + ph + 9, hint, C.text, "small")
    if menu.pad_name then
        shadowed(8, H - small_h - 6, string.format(_("Controller: %s"), menu.pad_name), C.text, "small")
    end
    win:show()
end

local function change(dir)
    if menu.item == 1 then
        menu.track = (menu.track - 1 + dir) % #TRACKS + 1
    elseif menu.item == 2 then
        menu.laps = (menu.laps - 1 + dir) % #LAPS + 1
    elseif menu.item == 3 then
        menu.hazards = (menu.hazards - 1 + dir) % #HAZARDS + 1
    end
end

-- What Enter does on the race, score and quit items. The score table
-- comes in a later step.
local mode = "menu"              -- "menu", "race" or "scores"
local score_view = nil           -- which table the score screen shows

local function activate()
    if menu.item == 4 then
        start_race(TRACKS[menu.track], menu.seed, LAPS[menu.laps], menu.hazards)
        mode = "race"
    elseif menu.item == 5 then
        score_view = { kind = TRACKS[menu.track], seed = menu.seed, laps = menu.laps,
                       hazards = menu.hazards }
        mode = "scores"
    elseif menu.item == 6 then
        settings_view.capture = false
        mode = "settings"
    elseif menu.item == 7 then
        win:close()
        os.exit(0)
    end
end

local function menu_key(e)
    local sc = e.scancode
    if sc == 0x01 then                                  -- Esc
        win:close()
        os.exit(0)
    elseif sc == 0x48 then menu.item = (menu.item - 2) % ITEMS + 1   -- Up
    elseif sc == 0x50 then menu.item = menu.item % ITEMS + 1         -- Down
    elseif sc == 0x4B then change(-1)                                -- Left
    elseif sc == 0x4D then change(1)                                 -- Right
    elseif sc == 0x1C then activate()                                -- Enter
    elseif menu.item == 1 and TRACKS[menu.track] == "generated" then
        if e.char and e.char:match("^%d$") then         -- type a track number
            local s = tostring(menu.seed) .. e.char
            if menu.typing ~= true then s = e.char end   -- the first digit starts afresh
            menu.typing = true
            menu.seed = tonumber(s:sub(1, 6))
            return
        elseif sc == 0x0E then                          -- Backspace
            local s = tostring(menu.seed):sub(1, -2)
            menu.seed = tonumber(s) or 0
            menu.typing = true
            return
        elseif sc == 0x31 then                          -- N: a new random track
            menu.seed = math.random(1, 999999)
        end
    end
    menu.typing = false
end

-- ---- Score tables -----------------------------------------------------------------
-- The ten best race times for each track, lap count and hazard setting
-- (a generated track by its number), in one text file in the user's own
-- folder: $LOCALAPPDATA/leptgp/scores, or ~/.config/leptgp/scores. A line
-- per time, fields split by tabs:
--
--   oval:-:3:Off <tab> 131067 <tab> 42730 <tab> 2026-12-14 <tab> Anna
--   key            total ms       best lap ms  date             name
--
-- A race with an invalid lap does not go in. Nothing breaks without the
-- folder: the times are then kept until the game quits.

local SCORE_MAX, NAME_MAX = 10, 16
local SCORE_HEADER = "# LeptOS GP scores 1"

local scores = nil                      -- key -> { {ms, best, date, name}, ... }, best first

local function score_path()
    local dir = data_dir()
    return dir and dir .. "/scores"
end

local function score_key(kind, seed, laps, hazards)
    return string.format("%s:%s:%d:%s", kind, kind == "generated" and tostring(seed) or "-",
                         laps, HAZARDS[hazards] or "Off")
end

local function sort_scores(list)
    table.sort(list, function(a, b) return a.ms < b.ms end)
    for i = #list, SCORE_MAX + 1, -1 do list[i] = nil end
end

local function load_scores()
    if scores then return scores end
    scores = {}
    local path = score_path()
    local f = path and io.open(path, "r")
    if not f then return scores end
    for line in f:lines() do
        local key, ms, best, date, name = line:match("^([^\t#][^\t]*)\t(%d+)\t(%d+)\t([^\t]*)\t(.*)$")
        if key then
            scores[key] = scores[key] or {}
            local list = scores[key]
            list[#list + 1] = { ms = tonumber(ms), best = tonumber(best), date = date, name = name }
        end
    end
    f:close()
    for __, list in pairs(scores) do sort_scores(list) end
    return scores
end

-- The file again, as another window of the game may have added times, with
-- the times only this one has (when the file could not be written).
local function reload_scores()
    local mine = load_scores()
    scores = nil
    load_scores()
    for key, list in pairs(mine) do
        local all = scores[key] or {}
        scores[key] = all
        for __, e in ipairs(list) do
            local there = false
            for __, o in ipairs(all) do
                if o.ms == e.ms and o.best == e.best and o.date == e.date and o.name == e.name then
                    there = true
                end
            end
            if not there then all[#all + 1] = e end
        end
        sort_scores(all)
    end
    return scores
end

local function save_scores()
    local keys = {}
    for key in pairs(scores) do keys[#keys + 1] = key end
    table.sort(keys)
    local out = { SCORE_HEADER }
    for __, key in ipairs(keys) do
        for __, e in ipairs(scores[key]) do
            out[#out + 1] = string.format("%s\t%d\t%d\t%s\t%s", key, e.ms, e.best, e.date, e.name)
        end
    end
    return write_file(score_path(), table.concat(out, "\n") .. "\n")
end

-- The place a time would take in its table, or nil if it is not in the ten.
local function score_place(key, ms)
    local list = load_scores()[key] or {}
    local place = 1
    for __, e in ipairs(list) do
        if e.ms <= ms then place = place + 1 end
    end
    return place <= SCORE_MAX and place or nil
end

local function add_score(key, ms, best, name)
    local list = reload_scores()[key] or {}
    scores[key] = list
    local ok, date = pcall(os.date, "%Y-%m-%d")
    if not ok or not date or date < "2000" then date = "" end
    name = name:gsub("[%c\t]", ""):gsub("^%s+", ""):gsub("%s+$", "")
    if name == "" then name = "driver" end
    local e = { ms = ms, best = best, date = date, name = name }
    list[#list + 1] = e
    sort_scores(list)
    save_scores()
    for i, x in ipairs(list) do if x == e then return i end end
end

-- ---- The ghost ------------------------------------------------------------------
-- The best clean race on each track, lap count and hazard setting drives
-- again as a pale car: the "ghost". A race records where the car is ten
-- times a second (its distance along the road and its place across it) and
-- the time it passes each checkpoint. A clean race faster than the ghost
-- becomes the new ghost, in its own file beside the scores:
-- leptgp/ghosts/<track>_<number>_<laps>_<hazards>. The file:
--
--   "LGPG1\n", total ms (u32), checkpoint count (u16), samples (u32),
--   the checkpoint times in ms (u32 each), then the samples: distance in
--   world units (i32) and the place across in 1/10000 of the half-width (i16).

local GHOST_MAGIC = "LGPG1\n"
local ghosts = {}                       -- key -> ghost (or false: none), as read

local function ghost_path(key)
    local path = score_path()
    if not path then return nil end
    local dir = path:match("^(.*)/[^/]*$") .. "/ghosts"
    if has_sys then sys.mkdir(dir) end
    return dir .. "/" .. key:gsub("[^%w%-]", "_")
end

local function load_ghost(key)
    if ghosts[key] ~= nil then return ghosts[key] or nil end
    ghosts[key] = false
    local path = ghost_path(key)
    local f = path and io.open(path, "rb")
    if not f then return nil end
    local data = f:read("a")
    f:close()
    if data:sub(1, #GHOST_MAGIC) ~= GHOST_MAGIC then return nil end
    local ok, g = pcall(function()
        local total, ncp, n, pos = string.unpack("<I4I2I4", data, #GHOST_MAGIC + 1)
        local g = { total = total / 1000, cp = {}, dist = {}, x = {} }
        for i = 1, ncp do g.cp[i], pos = string.unpack("<I4", data, pos); g.cp[i] = g.cp[i] / 1000 end
        for i = 1, n do
            local d, x
            d, x, pos = string.unpack("<i4i2", data, pos)
            g.dist[i], g.x[i] = d, x / 10000
        end
        return g
    end)
    if ok and #g.dist > 1 then ghosts[key] = g end
    return ghosts[key] or nil
end

local function save_ghost(key, g)
    ghosts[key] = g
    local out = { GHOST_MAGIC, string.pack("<I4I2I4", math.floor(g.total * 1000 + 0.5), #g.cp, #g.dist) }
    for i = 1, #g.cp do out[#out + 1] = string.pack("<I4", math.floor(g.cp[i] * 1000 + 0.5)) end
    for i = 1, #g.dist do
        local x = math.max(-32000, math.min(32000, math.floor(g.x[i] * 10000 + 0.5)))
        out[#out + 1] = string.pack("<i4i2", math.floor(g.dist[i] + 0.5), x)
    end
    write_file(ghost_path(key), table.concat(out))
    return true                         -- (unsaved it still drives until the game quits)
end

ghost_for = function(kind, seed, laps, hazards)
    return load_ghost(score_key(kind, seed, laps, hazards))
end

-- A clean race faster than the ghost (or the first) becomes the ghost.
local function keep_ghost(key)
    local old = load_ghost(key)
    if old and old.total <= race.total then return false end
    return save_ghost(key, { total = race.total, cp = race.cp_times,
                             dist = race.trace_dist, x = race.trace_x })
end

-- The name a new time is offered under: the last one typed, else the
-- login name (applaunch passes no environment: then the home folder's).
local last_name = nil
local function default_name()
    if last_name then return last_name end
    local n = os.getenv("USER") or os.getenv("LOGNAME")
    if (not n or n == "") and has_sys then
        local home = sys.home()
        n = home and home:match("([^/]+)/*$")
    end
    return (n and n ~= "") and n:sub(1, NAME_MAX) or "driver"
end

local function lap_index(laps)
    for i, n in ipairs(LAPS) do if n == laps then return i end end
    return 1
end

-- The race is over: is the time one for the table? Then the finish box
-- asks for a name.
local function on_finish()
    race.score_done = true
    for __, v in ipairs(race.lap_valid_list) do
        if not v then
            race.score_note = _("an invalid lap: no score")
            return
        end
    end
    race.key = score_key(track.kind, track.seed, race.laps, race.hazards)
    race.ms = math.floor(race.total * 1000 + 0.5)
    race.new_ghost = keep_ghost(race.key)
    local place = score_place(race.key, race.ms)
    if place then
        race.entry = { name = default_name(), place = place, held = race.down }
        race.keys, race.down = {}, {}
    else
        race.score_note = _("not in the top ten")
    end
end

-- Typing the name in the finish box.
local function name_key(e)
    local sc, entry = e.scancode, race.entry
    if sc == 0x1C then                                  -- Enter: keep it
        local best = race.best and math.floor(race.best * 1000 + 0.5) or race.ms
        local place = add_score(race.key, race.ms, best, entry.name)
        last_name = entry.name
        race.entry = nil
        race.score_note = string.format(_("%s in the score table"), ordinal(place))
        score_view = { kind = track.kind, seed = track.seed, laps = lap_index(race.laps),
                       hazards = race.hazards, highlight = place }
        mode = "scores"
    elseif sc == 0x01 then                              -- Esc: not this time
        race.entry = nil
        race.score_note = _("not saved")
    elseif sc == 0x0E then                              -- Backspace
        local cut = utf8.offset(entry.name, -1)
        if cut then entry.name = entry.name:sub(1, cut - 1) end
    elseif e.char and #e.char > 0 and e.char:byte(1) >= 32 and e.char ~= "\t"
           and (utf8.len(entry.name) or 0) < NAME_MAX then
        entry.name = entry.name .. e.char
    end
end

local function draw_scores()
    draw_menu_background()
    local v = score_view
    local big_h, menu_h, small_h = line_height("big"), line_height("menu"), line_height("small")
    local head = _("Score table")
    shadowed((W - text_width(head, "big")) // 2, 8, head, C.gold, "big")
    local name = v.kind == "generated" and generated_name(v.seed) or TRACK_NAMES[v.kind]
    local sub = string.format(ngettext("%s   %d lap   hazards %s", "%s   %d laps   hazards %s", LAPS[v.laps]),
                              name, LAPS[v.laps], HAZARD_TEXT[HAZARDS[v.hazards]])
    centred(10 + big_h, sub, C.text, "small")

    local pw = math.min(W - 16, 560)
    local px = (W - pw) // 2
    local py = 18 + big_h + small_h
    local row_h = math.max(small_h + 4, 20)
    local ph = (SCORE_MAX + 1) * row_h + 12
    win:fill(px, py, pw, ph, C.panel)
    local cols = { px + 14, px + 50, px + math.floor(pw * 0.46), px + math.floor(pw * 0.64),
                   px + math.floor(pw * 0.81) }
    local function line(y, cells, color)
        for i, c in ipairs(cells) do text(cols[i], y, c, color, "small") end
    end
    line(py + 6, { "", _("name"), _("total"), _("best lap"), _("date") }, C.dim)
    local list = load_scores()[score_key(v.kind, v.seed, LAPS[v.laps], v.hazards)] or {}
    for i = 1, SCORE_MAX do
        local y = py + 6 + i * row_h
        local e = list[i]
        if i == v.highlight then win:fill(px + 4, y - 2, pw - 8, row_h, 0x3A6EA5) end
        if e then
            line(y, { tostring(i), e.name, fmt_time(e.ms), fmt_time(e.best), e.date },
                 i == v.highlight and C.gold or C.text)
        else
            line(y, { tostring(i), "--" }, C.dim)
        end
    end
    local hint = _("Left/Right laps   Up/Down hazards   Esc back")
    win:fill(0, py + ph + 6, W, small_h + 6, 0x14202B)
    centred(py + ph + 9, hint, C.text, "small")
    win:show()
end

local function scores_key(e)
    local sc, v = e.scancode, score_view
    if sc == 0x01 or sc == 0x1C then mode = "menu"                  -- Esc, Enter
    elseif sc == 0x4B then v.laps = (v.laps - 2) % #LAPS + 1; v.highlight = nil
    elseif sc == 0x4D then v.laps = v.laps % #LAPS + 1; v.highlight = nil
    elseif sc == 0x48 then v.hazards = (v.hazards - 2) % #HAZARDS + 1; v.highlight = nil
    elseif sc == 0x50 then v.hazards = v.hazards % #HAZARDS + 1; v.highlight = nil
    end
end

-- ---- The settings screen ----------------------------------------------------------

local SETTING_ROWS = {
    { head = _("Audio") },
    { vol = "master", label = _("Master") },
    { vol = "music",  label = _("Music") },
    { vol = "sfx",    label = _("Sound effects") },
    { head = _("Controls"), keys = true },
}
for __, a in ipairs(ACTIONS) do SETTING_ROWS[#SETTING_ROWS + 1] = { action = a.id, label = a.label } end
SETTING_ROWS[#SETTING_ROWS + 1] = { reset = true, label = _("Reset controls to defaults") }

local function settings_say(text)
    settings_view.msg = text
    settings_view.msg_until = gfx.clock() + 2500
end

local function draw_settings()
    draw_menu_background()
    local v = settings_view
    local big_h, small_h = line_height("big"), line_height("small")
    local head = _("Settings")
    shadowed((W - text_width(head, "big")) // 2, 8, head, C.gold, "big")
    local pw = math.min(W - 16, 520)
    local px = (W - pw) // 2
    local py = 14 + big_h
    local row_h = math.max(small_h + 6, 22)
    local hint_h = small_h + 6
    local fit = math.max(4, (H - py - hint_h - 20) // row_h)
    local shown = math.min(#SETTING_ROWS, fit)
    if v.sel < v.top then v.top = v.sel end
    if v.sel >= v.top + shown then v.top = v.sel - shown + 1 end
    if v.top > 1 and SETTING_ROWS[v.top - 1].head then v.top = v.top - 1 end
    win:fill(px, py, pw, shown * row_h + 12, C.panel)
    local col1, col2 = px + math.floor(pw * 0.50), px + math.floor(pw * 0.74)
    for i = v.top, math.min(#SETTING_ROWS, v.top + shown - 1) do
        local r = SETTING_ROWS[i]
        local y = py + 6 + (i - v.top) * row_h
        local ty = y + (row_h - small_h) // 2
        local on = i == v.sel
        if r.head then
            text(px + 10, ty, r.head, C.gold, "small")
            if r.keys then
                text(col1, ty, _("main"), C.dim, "small")
                text(col2, ty, _("alternate"), C.dim, "small")
            end
        else
            if on and not r.action then win:fill(px + 4, y, pw - 8, row_h - 2, 0x3A6EA5) end
            local color = on and C.text or C.dim
            text(px + 24, ty, r.label, color, "small")
            if r.vol then
                local pct = settings[r.vol]
                local label = (on and "< " or "") .. pct .. "%" .. (on and " >" or "")
                text(col1, ty, label, color, "small")
                local bw = pw - (col2 - px) - 16
                win:fill(col2, y + row_h // 2 - 3, bw, 6, 0x0E161E)
                win:fill(col2, y + row_h // 2 - 3, bw * pct // 100, 6, on and C.gold or C.dim)
            elseif r.action then
                for slot = 1, 2 do
                    local x = slot == 1 and col1 or col2
                    local here = on and v.slot == slot
                    local s = key_name(BIND[r.action][slot])
                    if here and v.capture then s = _("press a key") end
                    if here then
                        win:fill(x - 6, y, math.max(90, text_width(s, "small") + 12), row_h - 2, 0x3A6EA5)
                    end
                    text(x, ty, s, here and C.gold or color, "small")
                end
            end
        end
    end
    local hint
    if v.msg and gfx.clock() < v.msg_until then
        hint = v.msg
    elseif v.capture then
        hint = _("press the key for it   Esc cancel")
    elseif SETTING_ROWS[v.sel].action then
        hint = _("Left/Right main or alternate   Enter change   Backspace clear   Esc back")
    elseif SETTING_ROWS[v.sel].vol then
        hint = _("Up/Down choose   Left/Right change   Esc back")
    else
        hint = _("Enter reset   Esc back")
    end
    local hy = py + shown * row_h + 18
    win:fill(0, hy - 3, W, hint_h, 0x14202B)
    centred(hy, hint, C.text, "small")
    win:show()
end

-- After the stream's volume changes (see the sound section).
local apply_volume, preview_sfx

local function settings_key(e)
    local v, sc = settings_view, e.scancode
    local r = SETTING_ROWS[v.sel]
    if v.capture and e.pad and e.scancode ~= 0x01 then return end   -- a key, not a pad button
    if v.capture then                                   -- the next key goes in the slot
        v.capture = false
        if sc == 0x01 and not e.extended then return end            -- Esc: cancel
        local ok, why = bind_key(r.action, v.slot, key_id(e))
        if why then settings_say(why) end
        return
    end
    if sc == 0x01 then
        mode = "menu"
    elseif sc == 0x48 or sc == 0x50 then                -- Up, Down: the next row that is not a heading
        local dir = sc == 0x48 and -1 or 1
        local i = v.sel
        repeat i = (i - 1 + dir) % #SETTING_ROWS + 1 until not SETTING_ROWS[i].head
        v.sel = i
    elseif (sc == 0x4B or sc == 0x4D) and r.vol then    -- Left, Right: a volume by 5%
        local n = settings[r.vol] + (sc == 0x4B and -5 or 5)
        settings[r.vol] = math.max(0, math.min(100, n))
        save_settings()
        if apply_volume then apply_volume("music") end
        if r.vol ~= "music" and preview_sfx then preview_sfx() end
    elseif (sc == 0x4B or sc == 0x4D) and r.action then -- Left, Right: main or alternate
        v.slot = sc == 0x4B and 1 or 2
    elseif sc == 0x1C and r.action then                 -- Enter: wait for a key
        v.capture = true
    elseif sc == 0x1C and r.reset then
        reset_bindings()
        save_settings()
        settings_say(_("the controls are back to the defaults"))
    elseif (sc == 0x0E or (sc == 0x53 and e.extended)) and r.action then   -- Backspace, Delete
        local ok, why = clear_key(r.action, v.slot)
        if not ok then settings_say(_("Cannot clear: ") .. why) end
    end
end

-- ---- Sound ------------------------------------------------------------------------
-- One stream, named "leptgp" (the volume mixer shows it under that name):
-- in the menu it plays the music, in a race the engine and the effects,
-- made up here sample by sample. Without audiod the game is just silent.
--
-- audiod's ring holds about 0.37 s of a stream. The music fills it at each
-- tick; the engine keeps only ENGINE_AHEAD queued, so what you hear is
-- never far behind what the car does.

local audio_ok, audio = pcall(require, "audio")
local RATE = 22050
local MUSIC_FILE = DIR .. "/music.raw"   -- raw 22050 Hz mono 16-bit, made at build time
local ENGINE_AHEAD = 2600                -- frames, about 0.12 s

local sound = {
    stream = nil, cap = 0,               -- the stream and its ring's size in frames
    music = nil,                         -- the open music file, or false: none
    buf = {}, buf_n = 0,                 -- the samples of one write
    phase = 0, freq = 40, amp = 0,       -- the engine, carried from write to write
    noise = 0, squeal = 0, rumble = 0,
    effects = {},                        -- sounds playing: { kind, t, dur, ... }
}

local function sound_open()
    if sound.stream or not audio_ok then return sound.stream end
    local s = audio.open(RATE, 1, "leptgp")
    if s then
        sound.stream = s
        sound.cap = s:space()            -- an empty ring: all of it is space
    end
    return s
end

local function sound_close()
    if sound.stream then
        sound.stream:close()
        sound.stream = nil
    end
    sound.level = nil
end

-- The stream plays the music (menu) or the engine and effects (race), at
-- the game's master volume times that one's. Set when it changes.
apply_volume = function(kind)
    sound.kind = kind or sound.kind
    local s = sound.stream
    if not s or not sound.kind then return end
    local v = math.floor(256 * settings.master * settings[sound.kind] / 10000 + 0.5)
    if v ~= sound.level then
        s:volume(v)
        sound.level = v
    end
end

-- The menu: hand audiod as much music as fits, from where it got to; at
-- the end of the file, round again from the start.
local function pump_music()
    if sound.music == nil then
        sound.music = io.open(MUSIC_FILE, "rb") or false
        if sound.music and sound.music:seek("end") < RATE * 2 then   -- an empty file: no music
            sound.music:close()
            sound.music = false
        end
        if sound.music then sound.music:seek("set", 0) end
    end
    if not sound.music then return end
    local s = sound_open()
    if not s then return end
    apply_volume("music")
    local space = s:space()
    while space > 0 do
        local chunk = sound.music:read(math.min(space, 4096) * 2)
        if not chunk or #chunk < 2 then
            sound.music:seek("set", 0)
        else
            s:write(chunk)
            space = space - #chunk // 2
        end
    end
end

-- Sound effects: a tone or a burst of noise with a falling envelope.
local EFFECTS = {
    light      = { dur = 0.16, tone = 620, amp = 5000 },
    go         = { dur = 0.45, tone = 1240, amp = 6000 },
    checkpoint = { dur = 0.07, tone = 1760, amp = 3000 },
    lap        = { dur = 0.26, tone = 660, tone2 = 990, amp = 4500 },
    invalid    = { dur = 0.35, tone = 180, buzz = true, amp = 4500 },
    thump      = { dur = 0.18, tone = 55, noise = 0.5, amp = 11000 },
    crash      = { dur = 0.45, noise = 1, amp = 14000 },
}

-- Settings: a chime at the sound effects' volume, on a short stream of its
-- own (the menu's stream plays the music, at the music's volume).
preview_sfx = function()
    if not audio_ok then return end
    if sound.preview then sound.preview:close() end
    local s = audio.open(RATE, 1, "leptgp")
    sound.preview = s
    if not s then return end
    s:volume(math.floor(256 * settings.master * settings.sfx / 10000 + 0.5))
    local e = EFFECTS.lap
    local out, phase = {}, 0
    local n = math.floor(e.dur * RATE)
    for i = 1, n do
        local t = i / RATE
        local env = 1 - t / e.dur
        phase = phase + (t > e.dur / 2 and e.tone2 or e.tone) / RATE
        out[i] = math.floor(math.sin(2 * math.pi * phase) * env * env * e.amp)
    end
    s:write(out)
    sound.preview_until = gfx.clock() + 1000
end

-- Where the revs are: five gears, each pulling the engine from low to high
-- revs; after a change up it drops back to about half.
local GEAR_TOP = { 0.20, 0.38, 0.57, 0.78, 1.0 }

local function engine_target()
    local ratio = race.speed / MAX_SPEED
    local pad = race.pad
    local throttle = (race.keys.up or (pad and pad.throttle > 0.3))
                     and not (race.keys.down or (pad and pad.brake > 0.3))
    if race.phase == "countdown" then
        -- On the grid: idling, revving up while you hold the throttle.
        return throttle and 120 or 42, throttle and 0.55 or 0.3
    end
    local lo, f = 0, 0
    for g, top in ipairs(GEAR_TOP) do
        if ratio <= top or g == #GEAR_TOP then
            f = math.max(0, math.min(1, (ratio - lo) / (top - lo)))
            if g > 1 then f = 0.45 + 0.55 * f end
            break
        end
        lo = top
    end
    local amp = (throttle and 0.75 or 0.4) * (race.phase == "finished" and 0.6 or 1)
    return 42 + 150 * f, amp
end

-- The race: make the next few hundredths of a second of sound and write
-- them. Called once a frame; dt is the frame's length.
local function pump_engine(dt)
    local events = race.events
    race.events = {}
    local s = sound_open()
    if not s then return end
    apply_volume("sfx")
    for __, kind in ipairs(events) do
        local e = EFFECTS[kind]
        if e then sound.effects[#sound.effects + 1] = { e = e, t = 0, phase = 0 } end
    end
    local n = ENGINE_AHEAD - (sound.cap - s:space())
    if n <= 0 then return end
    n = math.min(n, 4096)

    local muted = race.paused or race.confirm
    local f1, a1 = engine_target()
    local f0, a0 = sound.freq, sound.amp
    if muted then a1 = 0 end
    -- Tyres: a squeal on oil and in a spin, a rumble on the grass.
    local squeal_to = (race.slide > 0 or race.spin > 0.2) and race.speed > MAX_SPEED * 0.05 and 1 or 0
    local rumble_to = race.grass and race.speed > MAX_SPEED * 0.03 and 1 or 0
    if muted then squeal_to, rumble_to = 0, 0 end

    local buf, phase, noise = sound.buf, sound.phase, sound.noise
    local squeal, rumble = sound.squeal, sound.rumble
    local step = 1 / RATE
    local fx = sound.effects
    local random, sin, floor, pi2 = math.random, math.sin, math.floor, 2 * math.pi
    for i = 1, n do
        local k = i / n                                  -- glide to the new revs: no steps, no clicks
        local f = f0 + (f1 - f0) * k
        local a = a0 + (a1 - a0) * k
        phase = phase + f * step
        if phase >= 1 then phase = phase - 1 end
        -- The engine: a narrow pulse for the bark, a sawtooth for the body,
        -- and a little noise.
        local pulse = phase < 0.28 and 1 or -0.4
        local saw = 2 * phase - 1
        local r = random() * 2 - 1
        noise = noise + (r - noise) * 0.25              -- the noise, low-passed
        local v = (pulse * 0.55 + saw * 0.35 + noise * 0.25) * a * 11000
        squeal = squeal + (squeal_to - squeal) * 0.0008
        rumble = rumble + (rumble_to - rumble) * 0.002
        if squeal > 0.01 then
            v = v + sin(pi2 * (i + floor(phase * 7)) * 0.042) * squeal * 2600 + r * squeal * 1200
        end
        if rumble > 0.01 then v = v + noise * rumble * 5000 end
        for j = 1, #fx do
            local e = fx[j]
            if e.t < e.e.dur then
                local d = e.e
                local env = 1 - e.t / d.dur
                local tone = d.tone2 and e.t > d.dur / 2 and d.tone2 or d.tone
                local w = 0
                if tone then
                    e.phase = e.phase + tone * step
                    w = d.buzz and (e.phase % 1 < 0.5 and 1 or -1) or sin(pi2 * e.phase)
                end
                if d.noise then w = w * (1 - d.noise) + noise * 2 * d.noise end
                v = v + w * env * env * d.amp
                e.t = e.t + step
            end
        end
        if muted then v = 0 end
        if v > 32767 then v = 32767 elseif v < -32768 then v = -32768 end
        buf[i] = floor(v)
    end
    for i = n + 1, sound.buf_n do buf[i] = nil end
    sound.buf_n = n
    sound.phase, sound.noise, sound.freq, sound.amp = phase, noise, f1, a1
    sound.squeal, sound.rumble = squeal, rumble
    -- Effects that have finished.
    for j = #fx, 1, -1 do
        if fx[j].t >= fx[j].e.dur then table.remove(fx, j) end
    end
    s:write(buf)
end

-- ---- The main loop ---------------------------------------------------------------

local function quit()
    sound_close()
    win:close()
    os.exit(0)
end

-- A key in a race (or a controller's button, made into one).
local function race_key(e)
    local id = e.scancode + (e.extended and 0x100 or 0)
    if race.entry then                          -- typing a name for the score table
        -- A key still down from driving repeats: not a letter of the name.
        if not e.pressed then race.entry.held[id] = nil
        elseif e.pad or not race.entry.held[id] then name_key(e) end
        return
    end
    if not e.pad then race.down[id] = e.pressed or nil end
    local action = e.action or action_for(e)
    if DRIVING[action] and not e.pad then race.keys[action] = e.pressed end
    local sc = e.pressed and e.scancode
    local act = e.pressed and action
    if race.confirm then                        -- "Leave the race?"
        if sc == 0x1C then mode = "menu"
        elseif sc == 0x01 then race.confirm = false end
    elseif sc == 0x01 then                      -- Esc: ask, unless it is over
        if race.phase == "finished" then mode = "menu" else race.confirm = true end
    elseif sc == 0x1C and race.phase == "finished" then
        mode = "menu"                           -- Enter
    elseif act == "pause" and race.phase ~= "finished" then
        race.paused = not race.paused
    elseif act == "ghost" then
        ghost_shown = not ghost_shown
    elseif act == "restart" then                -- the same race again
        start_race(track.kind, track.seed, race.laps, race.hazards)
    end
end

-- ---- The controller ----------------------------------------------------------------
-- The first pad in the standard layout that inputd lists (gfx 1.8; an
-- older gfx has no gfx.pads, and then there is simply none). It is read
-- once a frame. Its buttons become the keys they stand for, so the menus
-- and the race need nothing new: A is Enter, B is Esc, the D-pad and the
-- left stick are the arrows (held, they repeat). In a race the stick and
-- the triggers are read as they are, into race.pad.

local PAD_DEAD = 0.18                   -- the stick's middle that does nothing
local pad = { id = nil, rumble = false, held = {}, next_list = 0,
              dir = nil, dir_next = 0 }

local function pad_find()
    pad.id, menu.pad_name = nil, nil
    if not gfx.pads then return end
    for __, p in ipairs(gfx.pads()) do
        if p.standard then
            pad.id, pad.rumble, menu.pad_name = p.id, p.rumble, p.name
            return
        end
    end
end

-- A button pressed this frame (held now, not the frame before).
local function pad_pressed(st, name)
    local was = pad.held[name]
    pad.held[name] = st[name]
    return st[name] and not was
end

-- The direction the D-pad or the stick points to, as an arrow's scancode.
local function pad_dir(st)
    if st.up or st.ly < -0.6 then return 0x48 end
    if st.down or st.ly > 0.6 then return 0x50 end
    if st.left or st.lx < -0.6 then return 0x4B end
    if st.right or st.lx > 0.6 then return 0x4D end
    return nil
end

-- Read the pad; hand each button pressed to `key` as a key event. In a
-- race (`racing`), the arrows are not keys: the stick steers.
local function pad_poll(key, racing)
    local now = gfx.clock()
    if now >= pad.next_list then        -- plugged in, pulled out: once a second
        pad.next_list = now + 1000
        local had = pad.id
        pad_find()
        if pad.id ~= had then pad.held, pad.dir = {}, nil; menu_dirty = true end
    end
    if not pad.id then race.pad = nil; return end
    local st = gfx.pad(pad.id)
    if not st or not st.lx then
        pad.next_list = 0               -- gone: look again next frame
        race.pad = nil
        return
    end
    if not has_focus then race.pad = nil; return end
    local function press(sc, action)
        key({ type = "key", pressed = true, scancode = sc, action = action, pad = true })
    end
    if racing then
        local x = st.lx
        if math.abs(x) < PAD_DEAD then x = 0
        else x = (x - (x > 0 and PAD_DEAD or -PAD_DEAD)) / (1 - PAD_DEAD) end
        if st.left then x = -1 elseif st.right then x = 1 end
        race.pad = { steer = x, throttle = st.rt > 0.05 and st.rt or (st.a and 1 or 0),
                     brake = st.lt > 0.05 and st.lt or (st.x and 1 or 0) }
        if pad_pressed(st, "start") then press(0, "pause") end
        if pad_pressed(st, "y") then press(0, "ghost") end
        if pad_pressed(st, "back") then press(0, "restart") end
        -- A is the throttle while racing; it answers the questions otherwise
        local asking = race.confirm or race.entry or race.phase == "finished"
        if pad_pressed(st, "a") and asking then press(0x1C) end
        if pad_pressed(st, "b") then press(0x01) end
    else
        race.pad = nil
        local ok = pad_pressed(st, "a")         -- each asked, so each one's
        if pad_pressed(st, "start") then ok = true end      -- held state is kept
        local back = pad_pressed(st, "b")
        if pad_pressed(st, "back") then back = true end
        if ok then press(0x1C) end
        if back then press(0x01) end
        local d = pad_dir(st)
        if d and (d ~= pad.dir or now >= pad.dir_next) then
            pad.dir_next = now + (d ~= pad.dir and 400 or 130)
            press(d)
        end
        pad.dir = d
    end
end

-- How a race's events feel: a crash thumps, a pothole jolts, oil shivers.
local FEEL = { crash = { 1, 0.6, 350 }, thump = { 0.5, 0.3, 150 }, slide = { 0, 0.4, 400 },
               go = { 0, 0.25, 120 } }
pad_feel = function(kind)
    local f = FEEL[kind]
    if f and pad.id and pad.rumble and has_focus then gfx.rumble(pad.id, f[1], f[2], f[3]) end
end

-- The race: frames are due on a fixed timeline (due, due + FRAME, ...), so
-- the 10 ms timer ticks even out to 30 frames a second.
local FRAME = 1000 / 30

local function run_race()
    local last = gfx.clock()
    local due = last
    sound_close()                       -- drop the music still queued
    sound.effects = {}
    while mode == "race" do
        local now = gfx.clock()
        local dt = math.min((now - last) / 1000, 0.1)
        last = now
        pad_poll(race_key, true)
        if not race.paused and not race.confirm then update(dt) end
        if race.phase == "finished" and not race.score_done then on_finish() end
        pump_engine(dt)
        render()
        due = due + FRAME
        if due < gfx.clock() then due = gfx.clock() end
        repeat
            local left = math.floor(due - gfx.clock())
            local e = win:wait(left > 0 and left or 1)
            if e.type == "close" then
                quit()
            elseif e.type == "key" then
                race_key(e)
            elseif e.type == "focus" then
                has_focus = e.focused
            end
            if e.type == "focus" and not e.focused then
                race.keys, race.down = {}, {}           -- no stuck keys
                if race.entry then race.entry.held = {} end
                -- and no car racing on unattended
                if race.phase ~= "finished" and not race.confirm then race.paused = true end
            elseif e.type == "resize" then
                W, H = e.width, e.height                -- the next frame fills it
            end
        until gfx.clock() >= due or mode ~= "race"
    end
    sound_close()                       -- the engine stops; the music starts again
end

math.randomseed(math.floor(gfx.clock()))
menu_dirty = true
while true do
    if mode == "race" then
        run_race()
        menu_dirty = true
    else
        -- Short waits keep the music fed; the menu is drawn again only when
        -- something changed (a key, a new size, a message running out).
        pump_music()
        if sound.preview and gfx.clock() >= sound.preview_until then
            sound.preview:close()
            sound.preview = nil
        end
        local msg_end = (menu.message and gfx.clock() >= menu.message_until)
                        or (settings_view.msg and gfx.clock() >= settings_view.msg_until)
        if menu_dirty or msg_end then
            if menu.message and gfx.clock() >= menu.message_until then menu.message = nil end
            if settings_view.msg and gfx.clock() >= settings_view.msg_until then settings_view.msg = nil end
            if mode == "scores" then draw_scores()
            elseif mode == "settings" then draw_settings()
            else draw_menu() end
            menu_dirty = false
        end
        local function menu_any_key(e)
            if mode == "scores" then scores_key(e)
            elseif mode == "settings" then settings_key(e)
            else menu_key(e) end
            menu_dirty = true
        end
        pad_poll(menu_any_key, false)
        local e = mode ~= "race" and win:wait(30) or { type = "timeout" }
        if e.type == "close" then
            quit()
        elseif e.type == "focus" then
            has_focus = e.focused
            menu_dirty = true
        elseif e.type == "key" and e.pressed then
            menu_any_key(e)
        elseif e.type == "resize" then
            W, H = e.width, e.height
            menu_dirty = true
        elseif e.type ~= "timeout" then
            menu_dirty = true               -- focus, expose: draw it again to be safe
        end
    end
end
