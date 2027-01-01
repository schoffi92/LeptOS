-- modtest: what a module offers (LP5): sys.modules() and lua -m.
--   lua --pack /apps/tests/share/luapack /apps/tests/share/luapack/modtest.lua
local sys = require "sys"
local ok = true
local function check(cond, what, got)
  print(("modtest: %s %s%s"):format(cond and "PASS" or "FAIL", what,
        cond and "" or (" (got " .. tostring(got) .. ")")))
  ok = ok and cond
end

check(sys._VERSION == "1.8", "sys 1.8", sys._VERSION)
for _, e in ipairs(sys.dir("/etc")) do
  if e.name == "passwd" then
    check(math.type(e.time) == "integer" and e.time > 1700000000 and e.time <= os.time(), "sys.dir: a file's time", e.time)
  end
end
local list = sys.modules()
local by = {}
for _, m in ipairs(list) do by[m.name] = m end
local sorted = true
for i = 2, #list do sorted = sorted and list[i - 1].name < list[i].name end
check(sorted, "sorted by name")
check(by.gfx and by.gfx.kind == "built-in" and by.gfx.version == require("gfx")._VERSION, "gfx: built-in, its version")
check(by.app and by.test and by.sys and by.audio, "the other built-in ones")
check(by.string and by.string.kind == "standard", "Lua's own: standard")
check(by.m and by.m.kind == "pack" and by.m.path:match("/mods/m%.lua$"), "the pack's mods/m.lua", by.m and by.m.path)
check(by.sub and by.sub.kind == "pack" and by.sub.path:match("/mods/sub/init%.lua$"), "a folder with init.lua")
check(by.cmod and by.cmod.kind == "pack" and by.cmod.path:match("/lib/lua/cmod%.so$"), "the pack's C module")
check(not by.hidden, "src/ is not on this pack's path: not listed")
check(not by.main and not by.modtest, "nothing from the pack's top: its lua.path has no \".\"")
check(by.cmod.version == nil, "not loaded: no version yet")
for _, m in ipairs(sys.modules(true)) do by[m.name] = m end
check(by.cmod.version == "1.0", "load = true: its _VERSION", by.cmod.version)

local function run(cmd)
  local p = io.popen(cmd .. " 2>&1")
  local out = p:read("a")
  local _g, _how, code = p:close()
  return out, code
end
local out, code = run("/bin/lua -m app")
check(code == 0 and out:find("^app 1%.0\n") and out:find("\n  save_config%(t%): saves them"), "lua -m app: version and _DOC lines", out)
out, code = run("/bin/lua -m gfx")
check(code == 0 and out:find("^gfx ") and out:find("\n  open%(%.%.%.%)"), "lua -m gfx: its functions", out:sub(1, 120))
out, code = run("/bin/lua -m cmod /apps/tests/share/luapack")
-- (after the pretend pack's own warnings about its lua.path, on stderr)
check(code == 0 and out:find("\ncmod 1%.0\n") and out:find("\n  counter%(%.%.%.%)"), "lua -m cmod <pack>: a pack's C module", out)
out, code = run("/bin/lua -m nosuchmod")
check(code == 1 and out:find("module 'nosuchmod' not found", 1, true), "lua -m: a module that is not there", out:sub(1, 120))
out, code = run("/bin/lua -m")
check(code == 0 and out:find("\ngfx +%d") and out:find("built%-in"), "lua -m: the list", out:sub(1, 200))

print(ok and "modtest: all checks passed" or "modtest: FAILED")
os.exit(ok and 0 or 1)
