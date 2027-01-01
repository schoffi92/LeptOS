-- keys.lua - shows what term.readkey() returns for each key you press.
--
-- Run it from the shell:   lua /keys.lua
-- Press keys (arrows, Ctrl+letters, Escape, ...); q ends.

local term = require("term")

local cols, rows = term.size()
print(("Terminal: %d columns, %d rows. Press keys; q ends."):format(cols, rows))

assert(term.raw())
while true do
  local key, bytes = term.readkey()
  if key == nil or key == "q" then
    break
  end
  local hex = bytes:gsub(".", function(c) return ("%02X "):format(c:byte()) end)
  io.write(("%-10s %s\n"):format(key, hex))
  io.flush()
end
term.restore()
print("Back to normal mode.")
