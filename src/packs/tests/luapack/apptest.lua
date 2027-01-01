-- apptest: require "app" at boot, in the pretend pack share/luapack:
--   lua --pack /apps/tests/share/luapack /apps/tests/share/luapack/apptest.lua
-- (as root: its folders go in root's home, and are removed at the end)
-- Who the app is (from the manifest), its folders, settings saved and
-- loaded (serialize), timers, and app.run's loop on a real window.
local app = require "app"
local gfx = require "gfx"
local sys = require "sys"

local ok = true
local function check(cond, what, got)
  print(("apptest: %s %s%s"):format(cond and "PASS" or "FAIL", what,
        cond and "" or (" (got " .. tostring(got) .. ")")))
  ok = ok and cond
end

-- who
local top = arg[0]:match("^(.*)/[^/]*$")
check(app._VERSION == "1.0", "app._VERSION", app._VERSION)
check(app.name == "luapack" and app.version == "1.0" and app.title == "luapacktest",
      "name, version and title from the manifest", app.name .. " " .. app.version .. " " .. app.title)
check(app.dir == top, "app.dir is the pack", app.dir)
local f = io.open(app.asset("mods/m.lua"))
check(f ~= nil, "app.asset finds a file in the pack", app.asset("mods/m.lua"))
if f then f:close() end
check(app.tr("no such text") == "no such text", "app.tr gives back what it cannot translate")

-- folders
local home = sys.home()
if home == "/" then home = "" end         -- root's home is /
check(app.data_dir() == home .. "/.local/share/luapack" and sys.dir(home .. "/.local/share/luapack") ~= nil,
      "app.data_dir is made", app.data_dir())
check(app.config_dir() == home .. "/.config/luapack", "app.config_dir", app.config_dir())

-- serialize (the co-op piece)
local ser = app._serialize
local function rt(v)                          -- write, then read back
  local good, text = pcall(ser, v)
  if not good then return nil, text end
  return load("return " .. text, "=rt", "t", {})()
end
local function fails(v, what)
  local good, err = pcall(ser, v)
  return not good and tostring(err):find(what, 1, true) ~= nil, err
end
local example = { size = 3, name = "x", [1] = 2.5, ["two words"] = true }
local good, text = pcall(ser, example)
check(good and text == '{\n    [1] = 2.5,\n    name = "x",\n    size = 3,\n    ["two words"] = true,\n}',
      "serialize: the example, keys in order", text)
check(pcall(ser, "a\"b\n\0c") and rt("a\"b\n\0c") == "a\"b\n\0c", "a string with quotes, a newline, a zero")
check(rt(-7) == -7 and math.type(rt(-7)) == "integer", "an integer stays an integer")
check(rt(2.0) == 2.0 and math.type(rt(2.0)) == "float", "2.0 stays a float", select(2, pcall(ser, 2.0)))
check(rt(0.1) == 0.1 and rt(1e300) == 1e300 and rt(-1.5e-9) == -1.5e-9, "floats read back equal")
check(rt(true) == true and rt(false) == false, "booleans")
local nested = rt({ a = { b = { c = "deep" } }, list = { 1, 2, 3 }, ["end"] = 1, [10] = "ten" })
check(nested and nested.a.b.c == "deep" and #nested.list == 3 and nested["end"] == 1 and nested[10] == "ten",
      "nested tables, a keyword key, a number key")
check(select(2, pcall(ser, {})) == "{}", "an empty table is {}", select(2, pcall(ser, {})))
local shared = { 1 }
check(pcall(ser, { shared, shared }), "the same table twice side by side")
local loop = {}
loop.me = loop
check(fails(loop, "inside itself"), "a table inside itself is refused", select(2, pcall(ser, loop)))
check(fails({ f = print }, "a function"), "a function is refused", select(2, pcall(ser, { f = print })))
check(fails(math.huge, "infinite") and fails(-math.huge, "infinite"), "infinity is refused",
      select(2, pcall(ser, math.huge)))
check(fails({ [true] = 1 }, "boolean key"), "a boolean key is refused", select(2, pcall(ser, { [true] = 1 })))

-- settings
os.remove(app.config_dir() .. "/config.lua")
local c = app.load_config({ volume = 5, name = "default" })
check(c.volume == 5 and c.name == "default", "nothing saved: the defaults")
c.volume, c.recent = 9, { "/a.png", "/b.png" }
local saved, err = app.save_config(c)
check(saved == true, "app.save_config", err)
check(not io.open(app.config_dir() .. "/config.lua.part"), "nothing left beside it")
local c2 = app.load_config({ volume = 5, name = "default", fresh = "new" })
check(c2.volume == 9 and c2.recent and c2.recent[2] == "/b.png" and c2.fresh == "new",
      "loaded back, with a new default filled in", c2.volume)
local fh = io.open(app.config_dir() .. "/config.lua", "w")
fh:write("os.exit(3)\n")                      -- code, not data: no os in its environment
fh:close()
check(pcall(app.load_config, { volume = 1 }) and app.load_config({ volume = 1 }).volume == 1,
      "a settings file that is code is not run")

-- timers and the loop
local win = assert(gfx.open(200, 100, "apptest"))
local started, frames, draws, ticks, quit, cancelled = nil, 0, 0, 0, false, false
function app.on_start(args) started = args end
function app.on_draw(w) draws = draws + 1; w:fill(0, 0, 200, 100, 0x336699) end
function app.on_frame(dt) frames = frames + 1 end
function app.on_quit() quit = true end
app.every(20, function() ticks = ticks + 1 end)
local gone = app.after(40, function() cancelled = true end)
app.cancel(gone)
app.after(200, app.quit)
local t0 = gfx.clock()
app.run(win, { frame_ms = 20 })
local took = gfx.clock() - t0
win:close()
check(started == arg, "on_start gets arg")
check(quit, "on_quit after the loop")
check(took >= 180 and took < 2000, "app.quit from a timer ends the loop", took)
check(frames >= 4, "on_frame every frame_ms", frames)
check(draws >= 4, "on_draw after frames and timers", draws)
check(ticks >= 4, "app.every repeats", ticks)
check(not cancelled, "app.cancel stops a timer")

-- leave nothing behind
os.remove(app.config_dir() .. "/config.lua")
os.remove(app.config_dir() .. "/config.lua.new")
os.remove(app.config_dir())
os.remove(app.data_dir())

print(ok and "apptest: all checks passed" or "apptest: FAILED")
os.exit(ok and 0 or 1)
