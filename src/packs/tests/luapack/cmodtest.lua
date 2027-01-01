-- cmodtest: Lua C modules (LP4). The pretend pack's lib/lua/cmod.so
-- (src/packs/tests/luacmod/cmod.c), loaded by require through dlopen.
--   lua --pack /apps/tests/share/luapack /apps/tests/share/luapack/cmodtest.lua
local ok = true
local function check(cond, what, got)
  print(("cmodtest: %s %s%s"):format(cond and "PASS" or "FAIL", what,
        cond and "" or (" (got " .. tostring(got) .. ")")))
  ok = ok and cond
end

local pack = package.pack and package.pack.dir or "?"
local first = pack .. "/lib/lua/?.so;"
check(package.cpath:sub(1, #first) == first, "the pack's lib/lua first on package.cpath", package.cpath)
check(package.cpath:sub(#first + 1) == "/lib/lua/?.so", "then /lib/lua's, and nothing else (no ./?.so)", package.cpath)

local good, cmod = pcall(require, "cmod")
check(good and type(cmod) == "table", "require \"cmod\" loads lib/lua/cmod.so", cmod)
if not good then print("cmodtest: FAILED"); os.exit(1) end
check(cmod._VERSION == "1.0", "its _VERSION")
check(cmod.add(2, 3.5) == 5.5, "a function: add")
check(cmod.greet("jack") == "hello, jack" and cmod.greet() == "hello, world", "strings in and out")
local e1 = select(2, pcall(cmod.add, "x", 1))
check(tostring(e1):find("bad argument #1 to '", 1, true) and tostring(e1):find("add' (number expected", 1, true),
      "a wrong argument is reported", e1)
local e2 = select(2, pcall(cmod.fail, 7))
check(tostring(e2):find("cmod: failed on purpose (7)", 1, true), "luaL_error reaches Lua", e2)
check(select("#", cmod.call(function(a, b) return a * b, "x" end, 6, 7)) == 2
      and cmod.call(function(a, b) return a * b end, 6, 7) == 42, "a call back into Lua")

local c = cmod.counter(10)
c:inc():inc(5)
check(c:get() == 16 and tostring(c) == "counter(16)", "a userdata with methods", tostring(c))
local e3 = select(2, pcall(c.get, {}))
check(tostring(e3):find("cmod.counter expected", 1, true), "a method on the wrong value", e3)
local before = cmod.collected()
for i = 1, 100 do cmod.counter(i) end
collectgarbage("collect"); collectgarbage("collect")
check(cmod.collected() - before >= 100, "__gc runs when they are collected", cmod.collected() - before)

local extra = require "cmod.extra"
check(extra.answer == 42, "a second module in the same .so (luaopen_cmod_extra)")
check(require "cmod" == cmod, "loaded once")

local e4 = select(2, pcall(require, "nosuchmod"))
check(tostring(e4):find("lib/lua/nosuchmod.so", 1, true), "a module not there: the .so places looked at", e4)
local f, e5 = package.loadlib(pack .. "/lib/lua/cmod.so", "luaopen_nothere")
check(f == nil and tostring(e5):find("undefined symbol", 1, true), "loadlib: a function the .so does not have", e5)
local g = package.loadlib(pack .. "/lib/lua/cmod.so", "luaopen_cmod")
check(type(g) == "function" and g().add(1, 1) == 2, "loadlib: luaopen_cmod by hand")
local h, e6 = package.loadlib("/no/such.so", "*")
check(h == nil and e6, "loadlib: a file that is not there", e6)

-- The manifest's lua.modules: this pack's says "cmod": "1.0", and it
-- started; luamodver's says "2.0" of the same module, and is refused.
local p = io.popen("/bin/lua --test /apps/tests/share/luamodver 2>&1")
local out = p:read("a")
local _g, _how, code = p:close()
check(code == 1 and out:find("module 'cmod' needs 2.0, installed 1.0", 1, true),
      "a module of the pack's own, the wrong version: refused", out)

print(ok and "cmodtest: all checks passed" or "cmodtest: FAILED")
os.exit(ok and 0 or 1)
