-- app.lua - require "app": what a Lua app needs besides drawing (docs/lua_api.md).
--
-- Compiled into /bin/lua (luaapp.c, tools/lua2c.sh); this file is the source.
--
--   local app = require "app"
--
--   app.name, app.version, app.title    the pack's, from its manifest (lua --pack);
--                                       run by hand: the script's name, "0"
--   app.dir                             the pack's folder (by hand: the script's)
--   app.asset("img/logo.png")           a file in it
--   app.data_dir()                      ~/.local/share/<name>, made if missing
--   app.config_dir()                    ~/.config/<name>, made if missing
--   app.load_config(defaults)           the settings saved last time, with
--                                       defaults for what is missing
--   app.save_config(t)                  save them (~/.config/<name>/config.lua)
--   app.tr("Open")                      translated (gettext, domain <name>)
--
-- An optional main loop for a gfx window, with the same shape as require
-- "daemon": define what you need, then app.run(win).
--
--   function app.on_start(args) end     once, before the loop (args: arg)
--   function app.on_draw(win) end       paint; app.run shows the window after
--   function app.on_frame(dt) end       every frame, with frame_ms (games)
--   function app.on_key(e) end          key events (gfx: e.pressed, e.char ...)
--   function app.on_mouse(e) end        mouse events
--   function app.on_resize(w, h) end    the window's new inside size
--   function app.on_look(e) end         the user changed the theme or font
--   function app.on_event(e) end        any other event
--   function app.on_close() end         the close button: false keeps it open
--   function app.on_quit() end          once, after the loop
--
--   app.run(win [, { frame_ms = 16 }])  the loop, until app.quit() or close
--   app.redraw()                        on_draw again after this event
--   app.quit()                          end the loop
--   app.after(ms, fn), app.every(ms, fn) -> id;  app.cancel(id)   timers
--
-- After an event handler, the window is drawn again unless it returned
-- false (so a handler for mouse moves returns false when nothing changed).

local sys = require "sys"

local app = { _VERSION = "1.0" }           -- = LUAMOD_APP_VERSION (luamods.h)

-- What lua -m app shows: a line for each field (lua_api.md has the rest).
app._DOC = {
    "require \"app\": an app's name and files, its settings, timers, a window loop",
    name = "name: the pack's name (from its manifest), or the script's",
    version = "version: the pack's version",
    title = "title: the pack's title",
    dir = "dir: the pack's folder",
    asset = "asset(path): a file in the pack, app.dir .. \"/\" .. path",
    tr = "tr(text): text in the user's language (gettext, domain = app.name)",
    data_dir = "data_dir(): ~/.local/share/<name>, made if missing",
    config_dir = "config_dir(): ~/.config/<name>, made if missing",
    load_config = "load_config([defaults]): the saved settings, defaults for what is missing",
    save_config = "save_config(t): saves them; true, or nil and why",
    after = "after(ms, fn): fn once, after ms; an id",
    every = "every(ms, fn): fn every ms; an id",
    cancel = "cancel(id): stops a timer",
    run = "run(win [, { frame_ms = n }]): the loop; on_start, on_draw, on_key, ... (lua_api.md)",
    redraw = "redraw(): draw again after this event",
    quit = "quit(): end the loop",
}

-- ---------------------------------------------------------------------------
-- Who we are
-- ---------------------------------------------------------------------------
local pack = package.pack                  -- set by lua --pack (main.c)
local script = arg and arg[0] or ""

app.dir = pack and pack.dir or script:match("^(.*)/[^/]*$") or "."
app.name = pack and pack.name ~= "" and pack.name
    or os.getenv("LEPT_APP") or script:match("([^/]+)%.lua$") or "lua"
app.version = pack and pack.version ~= "" and pack.version or "0"
app.title = pack and pack.title ~= "" and pack.title or app.name

function app.asset(rel)
    return app.dir .. "/" .. rel
end

app.tr = sys.gettext(app.name)

-- ---------------------------------------------------------------------------
-- Folders and settings
-- ---------------------------------------------------------------------------

-- Make each folder of an absolute path that is missing.
local function mkdirs(path)
    local at = ""
    for part in path:gmatch("[^/]+") do
        at = at .. "/" .. part
        if not sys.dir(at) then sys.mkdir(at) end
    end
    return path
end

local function home()
    local h = sys.home()
    return (h and h ~= "/") and h or ""
end

function app.data_dir()   return mkdirs(home() .. "/.local/share/" .. app.name) end
function app.config_dir() return mkdirs(home() .. "/.config/" .. app.name) end

--[[
  serialize(v, indent) -> string

  Write the value v as Lua source that, after "return ", gives back an
  equal value: app.save_config writes "return " .. serialize(t) .. "\n"
  and app.load_config reads it with loadfile (in an empty environment, so
  the file is data, not code).

  What v may be, and how to write it:
    - a string: string.format("%q", v)     (quotes and escapes for you)
    - an integer (math.type(v) == "integer"): tostring(v)
    - a float: string.format("%.17g", v)   (all its digits: it reads back
      equal), but a float that is not finite (inf, -inf, nan) is an error,
      and one that looks like an integer must stay a float: 2.0 is written
      "2.0", not "2" (hint: if the %.17g text has no ".", "e", "n" or "i",
      add ".0")
    - true / false: tostring(v)
    - a table: "{\n", then one line per entry, then indent .. "}"
        * the entries sorted by key, so the file does not change between
          saves: numbers first (in order), then strings (in order); any
          other key type is an error
        * each line is indent .. "    " .. key .. " = " .. value .. ",\n"
          where key is the bare name if it is a string that is a Lua
          identifier (^[%a_][%w_]*$ and not a keyword: use the KEYWORDS
          set below), else "[" .. serialize(key) .. "]"; and value is
          serialize(value, indent .. "    ")
        * an empty table is "{}"
        * a table met again inside itself (a cycle) is an error: keep the
          tables you are inside in `seen` (set before the entries, cleared
          after: the same table twice side by side is fine)
    - anything else (a function, userdata, nil inside a table cannot
      happen) is an error

  Errors: error("app.save_config: <what> cannot be saved", 0) with what it
  was, e.g. "a function", "an infinite number", "a table inside itself",
  "a boolean key". indent defaults to "".

  Example: serialize({ size = 3, name = "x", [1] = 2.5, ["two words"] = true })
  gives

    {
        [1] = 2.5,
        name = "x",
        size = 3,
        ["two words"] = true,
    }
]]
local KEYWORDS = {}
for w in ([[and break do else elseif end false for function global goto if in
            local nil not or repeat return then true until while]]):gmatch("%a+") do
    KEYWORDS[w] = true
end

local function fail(what) error("app.save_config: " .. what .. " cannot be saved", 0) end

-- Keys in a fixed order: numbers first (in order), then strings (in order).
local function key_before(a, b)
    local ta, tb = type(a), type(b)
    if ta ~= tb then return ta == "number" end
    return a < b
end

local function serialize(v, indent, seen)
    indent = indent or ""
    seen = seen or {}
    local t = type(v)
    if t == "string" then
        return string.format("%q", v)
    elseif t == "boolean" then
        return tostring(v)
    elseif t == "number" then
        if math.type(v) == "integer" then return tostring(v) end
        if v ~= v then fail("a number that is not a number (nan)") end
        if v == math.huge or v == -math.huge then fail("an infinite number") end
        local s = string.format("%.17g", v)
        if not s:find("[%.eEni]") then s = s .. ".0" end    -- 2.0 stays a float
        return s
    elseif t == "table" then
        if seen[v] then fail("a table inside itself") end
        local keys = {}
        for k in pairs(v) do
            local kt = type(k)
            if kt ~= "number" and kt ~= "string" then fail("a " .. kt .. " key") end
            keys[#keys + 1] = k
        end
        if #keys == 0 then return "{}" end
        table.sort(keys, key_before)
        seen[v] = true
        local inner = indent .. "    "
        local out = { "{\n" }
        for _k, k in ipairs(keys) do
            local name
            if type(k) == "string" and k:match("^[%a_][%w_]*$") and not KEYWORDS[k] then
                name = k
            else
                name = "[" .. serialize(k, inner, seen) .. "]"
            end
            out[#out + 1] = inner .. name .. " = " .. serialize(v[k], inner, seen) .. ",\n"
        end
        seen[v] = nil                      -- the same table again, beside this one, is fine
        out[#out + 1] = indent .. "}"
        return table.concat(out)
    end
    fail("a " .. t)
end

local function config_path() return app.config_dir() .. "/config.lua" end

-- The settings saved last time (a table), with defaults for every key that
-- is missing. Nothing saved, or a file that is not a table: the defaults.
function app.load_config(defaults)
    local t = {}
    local chunk = loadfile(config_path(), "t", {})
    if chunk then
        local ok, v = pcall(chunk)
        if ok and type(v) == "table" then t = v end
    end
    for k, v in pairs(defaults or {}) do
        if t[k] == nil then t[k] = v end
    end
    return t
end

-- Save the settings: true, or nil and why. Written beside the old ones first
-- and then put in their place: a full disk or a crash leaves the old settings.
function app.save_config(t)
    local ok, text = pcall(serialize, t)
    if not ok then return nil, text end
    local done, err = sys.savefile(config_path(), "-- " .. app.name ..
        "'s settings, written by require \"app\"\nreturn " .. text .. "\n")
    if not done then return nil, err end
    return true
end

app._serialize = serialize                 -- for the tests (luatest's apptest)

-- ---------------------------------------------------------------------------
-- Timers
-- ---------------------------------------------------------------------------
local timers, next_id = {}, 0              -- id -> { due =, every =, fn = }

local function clock() return (require "gfx").clock() end

local function add_timer(ms, fn, every)
    next_id = next_id + 1
    timers[next_id] = { due = clock() + ms, every = every and math.max(1, ms) or nil, fn = fn }
    return next_id
end

function app.after(ms, fn) return add_timer(ms, fn, false) end
function app.every(ms, fn) return add_timer(ms, fn, true) end
function app.cancel(id) timers[id] = nil end

-- Run the timers that are due; the time of the next one, or nil. The due
-- ones are gathered first: a timer's function may add or cancel timers,
-- which must not happen while pairs() walks the table.
local function run_timers(now)
    local due = {}
    for id, t in pairs(timers) do
        if now >= t.due then due[#due + 1] = id end
    end
    table.sort(due)                        -- in the order they were made
    for _k, id in ipairs(due) do
        local t = timers[id]
        if t then                          -- (not cancelled by an earlier one)
            if t.every then t.due = now + t.every else timers[id] = nil end
            t.fn()
            app.redraw()
        end
    end
    local soonest
    for _id, t in pairs(timers) do
        if not soonest or t.due < soonest then soonest = t.due end
    end
    return soonest
end

-- ---------------------------------------------------------------------------
-- The loop
-- ---------------------------------------------------------------------------
local running, dirty = false, true

function app.redraw() dirty = true end
function app.quit() running = false end

-- Call app[name](...) if it is defined; a false result means "no redraw".
local function call(name, ...)
    local fn = app[name]
    if fn == nil then return nil end
    return fn(...)
end

local function handle(e)
    local r
    if e.type == "close" then
        if call("on_close") ~= false then running = false end
        return
    elseif e.type == "key" then r = call("on_key", e)
    elseif e.type == "mouse" then r = call("on_mouse", e)
    elseif e.type == "resize" then r = call("on_resize", e.width, e.height)
    elseif e.type == "look" then r = call("on_look", e)
    elseif e.type == "timeout" then return
    else r = call("on_event", e)
    end
    if r ~= false then dirty = true end
end

-- The window's loop: until app.quit() or the close button. opts.frame_ms:
-- call on_frame(dt) (dt in seconds) and draw about that often.
function app.run(win, opts)
    local frame_ms = opts and opts.frame_ms
    app.win = win
    running, dirty = true, true
    call("on_start", arg or {})
    local last = clock()
    local next_frame = frame_ms and last + frame_ms
    while running do
        local now = clock()
        local wake = run_timers(now)
        if next_frame and (not wake or next_frame < wake) then wake = next_frame end
        if dirty and app.on_draw then
            app.on_draw(win)
            win:show()
            dirty = false
        end
        if not running then break end
        local wait = wake and math.max(0, math.floor(wake - clock())) or nil
        handle(win:wait(wait))
        now = clock()
        if next_frame and now >= next_frame then
            call("on_frame", (now - last) / 1000)
            last = now
            next_frame = math.max(next_frame + frame_ms, now)
            dirty = true
        end
    end
    call("on_quit")
end

return app
