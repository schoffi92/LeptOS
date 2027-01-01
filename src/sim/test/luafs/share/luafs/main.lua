-- luafs: Lua's files in the LeptOS simulator (make sim-check).
--
-- Run by siminit --app src/sim/test/luafs, as jack, the way applaunch runs
-- a Lua app: lua --pack /apps/luafs /apps/luafs/share/luafs/main.lua and
-- the manifest's args ("${pack}" is the mount point). Lua's io and os go
-- through LeptOS's file system, as on LeptOS. PASS/FAIL lines; the exit
-- code is the number of failures.
local sys = require "sys"

local failures = 0
local function check(ok, what, got)
    print((ok and "PASS" or "FAIL") .. " luafs: " .. what ..
          (not ok and got ~= nil and " (got " .. tostring(got) .. ")" or ""))
    if not ok then failures = failures + 1 end
end

local helper, two = ...
check(helper == "/apps/luafs/share/luafs/helper.lua" and two == "two",
      "the manifest's args, ${pack} replaced")
check(dofile(helper).answer == 42, "dofile from the app's folder")

local home = sys.home()
check(home == "/home/jack", "sys.home() is jack's home")
check(os.getenv("HOME") == home and os.getenv("USER") == "jack", "HOME and USER")

local path = home .. "/luafs.txt"
local f = assert(io.open(path, "w"))
f:write("one\n", "two\n")
f:close()
local lines = {}
for l in io.lines(path) do lines[#lines + 1] = l end
check(#lines == 2 and lines[2] == "two", "io.open/write, io.lines")

local names = {}
for _, e in ipairs(sys.dir(home)) do names[e.name] = e end
check(names["luafs.txt"] and names["luafs.txt"].size == 8, "sys.dir lists it, 8 bytes")

check(os.rename(path, home .. "/luafs2.txt"), "os.rename")
check(io.open(path) == nil, "the old name is gone")
check(os.remove(home .. "/luafs2.txt"), "os.remove")

local ok, msg = io.open("/etc/passwd", "w")
check(ok == nil and msg:find("Permission denied"), "root's file for writing: " .. tostring(msg))
check(io.open("/etc/passwd"):read("l"):sub(1, 5) == "root:", "but reading it")

local t = io.tmpfile()
t:write("scratch")
t:seek("set")
check(t:read("a") == "scratch", "io.tmpfile")
t:close()

check(io.open("/apps/luafs/manifest.json"):read("a"):find('"luafs"') ~= nil,
      "the app's own manifest")
check(io.open("/apps/luafs/new.txt", "w") == nil, "the app's folder is root's")

-- LeptOS's sh and tools, as the app would run them on LeptOS.
check(os.execute() == true, "os.execute(): there is a shell")
local ok, how, code = os.execute("exit 3")
check(ok == nil and how == "exit" and code == 3, "os.execute: the exit code")
local p = io.popen("pwd; ls /apps/luafs | sort")
local out = p:read("a")
check(p:close() and out == "/home/jack\nmanifest.json\nshare\n", "io.popen: pwd, ls, sort", out)
p = io.popen("tr a-z A-Z > piped.txt", "w")
p:write("written through a pipe\n")
p:close()
local f = io.open("/home/jack/piped.txt")
check(f and f:read("a") == "WRITTEN THROUGH A PIPE\n", "io.popen(..., \"w\"): the command's stdin")
if f then f:close() end
check(os.remove("piped.txt"), "os.remove, relative to the home")

print("luafs: " .. failures .. " failure(s)")
os.exit(failures)
