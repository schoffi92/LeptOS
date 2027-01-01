-- simcmod: Lua C modules in the simulator (make sim-check). Run as jack by
-- siminit --cmodules DIR --app: the app's lib/lua/*.so stand for LeptOS's
-- (no PC could load them), and DIR has the modules built by src/sim/cc:
--   cmod        src/packs/tests/luacmod/cmod.c, the boot test's own
--   sub.files   csrc/files.c: the C library, on the simulated files
--   nocopy      only in the pack
--   extra       only in DIR
--   alien       in DIR, but not made by simcc
local failures = 0
local function check(ok, what, got)
    print((ok and "PASS" or "FAIL") .. " simcmod: " .. what .. (ok and "" or " (got " .. tostring(got) .. ")"))
    if not ok then failures = failures + 1 end
end
local function why(name) return tostring(select(2, pcall(require, name))) end

check(package.cpath == "/apps/simcmod/lib/lua/?.so;/lib/lua/?.so", "package.cpath, as on LeptOS", package.cpath)
check(package.config:sub(1, 1) == "/", "the folder separator, as on LeptOS", package.config:sub(1, 1))

local good, cmod = pcall(require, "cmod")
check(good, 'require "cmod"', cmod)
if not good then os.exit(1) end
check(cmod._VERSION == "1.0" and cmod.add(2, 3.5) == 5.5 and cmod.greet("jack") == "hello, jack", "its functions")
local _, e = pcall(cmod.fail, 7)
check(tostring(e):find("cmod: failed on purpose (7)", 1, true), "an error raised in C", e)
_, e = pcall(cmod.add, "x", 1)
check(tostring(e):find("number expected, got string", 1, true), "a wrong argument", e)
check(cmod.call(function(a, b) return a * b end, 6, 7) == 42, "a call back into Lua")
_, e = pcall(cmod.call, function() error("from Lua") end)
check(tostring(e):find("from Lua", 1, true), "an error through C", e)
local c = cmod.counter(10):inc():inc(5)
check(c:get() == 16 and tostring(c) == "counter(16)", "a userdata with methods", c)
for i = 1, 100 do cmod.counter(i) end
collectgarbage() collectgarbage()
check(cmod.collected() >= 100, "__gc", cmod.collected())
check(require "cmod.extra".answer == 42, "a second module in the same file")

local files = require "sub.files"
local path = os.getenv("HOME") .. "/simcmod.txt"
check(files.write(path, "from C"), "C writes a file")
local f = assert(io.open(path))
check(f:read("a") == "from C:42\nend\n", "Lua reads it")
f:close()
check(files.read(path) == "from C:42\nend\n", "and C, with open and read")
local size, uid = files.info(path)
check(size == 14 and uid == 1000, "stat: its size, and jack its owner", ("%s, %s"):format(size, uid))
check(files.has(os.getenv("HOME"), "simcmod.txt") and files.has("/apps/simcmod", "main.lua"), "opendir")
check(os.remove(path) and not files.info(path), "gone when Lua removes it")
local ok, msg, code = files.write("/usr/simcmod.txt", "no")
check(not ok and code == 13, "LeptOS's rules: jack may not write in /usr", msg)
local id, cwd = files.whoami()
check(id == 1000 and cwd == "/home/jack", "getuid, getcwd", ("%s, %s"):format(id, cwd))
check(files.say("PASS simcmod: stdout from C\n"), "stdout")
check(files.memory(1000) == "0 999 1.50", "malloc, qsort, snprintf", files.memory(1000))

local m = why("nocopy")
check(m:find("no build of it for this PC (leptos-cc --sim, leptos-sim --cmodules DIR)", 1, true)
      and m:find("nocopy.so", 1, true),
      "no copy for the PC: the message says what to do", m)
m = why("extra")
check(m:find("module 'extra' not found", 1, true), "in DIR but not in the pack: not found, as on LeptOS", m)
m = why("alien")
check(m:find("not made by this devkit's leptos-cc --sim", 1, true), "a library of another kind is refused", m)
local g, e2 = package.loadlib("/apps/simcmod/lib/lua/cmod.so", "luaopen_nothere")
check(not g and e2:find("undefined symbol", 1, true), "loadlib: a function it has not", e2)
local h = package.loadlib("/no/such.so", "*")
check(h == nil, "loadlib: a file that is not there")

print("simcmod: " .. (failures == 0 and "all passed" or failures .. " failed"))
os.exit(failures == 0 and 0 or 1)
