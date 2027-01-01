-- luaterm: a terminal app in the LeptOS simulator (make sim-check).
--
-- Run in LeptOS's Terminal (the manifest's "terminal": true), as applaunch
-- runs one: print and io.read go through ptyd, and term sees a terminal.
-- driver.txt types a line; what came back is written to /tmp/luaterm.out
-- for it to check.
local term = require "term"

local cols, rows = term.size()
print("Hello from Lua in the LeptOS Terminal.")
print(("term.isatty(): %s, term.size(): %s x %s"):format(tostring(term.isatty()), cols, rows))
io.write("Your name? ")
local name = io.read("l")
print("Hello, " .. tostring(name) .. "!")
local f = assert(io.open("/tmp/luaterm.out", "w"))
f:write(("%s %s %s\n"):format(tostring(term.isatty()), cols and cols > 0 and "size" or "nosize",
                               string.upper(name or "")))
f:close()
-- Wait for a key in raw mode (term.raw, term.readkey), as a game would.
io.write("Press a key. ")
io.stdout:flush()
term.raw()
local k = term.readkey()
term.restore()
print("\nGot " .. tostring(k) .. ".")
local f = assert(io.open("/tmp/luaterm.key", "w"))
f:write(tostring(k), "\n")
f:close()
