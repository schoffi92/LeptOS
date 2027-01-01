-- gfxwaittest.lua - boot self-test of gfx.wait (gfx 1.5): two windows, each
-- one's events arriving with the right e.window.
--
-- w:focus() moves the keyboard focus: the display tells the window that
-- loses it and the one that gets it, so focusing each window in turn
-- gives events for both, in a known order.

local gfx = require "gfx"
local ok = true

local function check(cond, what, got)
  print(("gfxwaittest: %s %s (got %s)"):format(cond and "PASS" or "FAIL", what, tostring(got)))
  ok = ok and cond
end

check(tonumber(gfx._VERSION) >= 1.5, "gfx version 1.5 or later", gfx._VERSION)
local a = assert(gfx.open(160, 90, "gfxwait A"))
local b = assert(gfx.open(160, 90, "gfxwait B"))
for _, w in ipairs({ a, b }) do
  w:fill(0, 0, 160, 90, w == a and 0x305080 or 0x805030)
  w:show()
end

-- Every focus event until things are quiet: { window, focused }.
local function focus_events()
  local seen = {}
  while true do
    local e = gfx.wait(400)
    if e.type == "timeout" then return seen end
    if e.type == "focus" then seen[#seen + 1] = { e.window, e.focused } end
  end
end

focus_events()                          -- whatever opening the windows caused
a:focus()
local got = focus_events()
local a_gets = false
for _, f in ipairs(got) do a_gets = a_gets or (f[1] == a and f[2]) end
check(a_gets, "a:focus(): A's focus event comes with e.window == A", #got)
b:focus()
got = focus_events()
local b_gets, a_loses = false, false
for _, f in ipairs(got) do
  b_gets = b_gets or (f[1] == b and f[2])
  a_loses = a_loses or (f[1] == a and not f[2])
end
check(b_gets, "b:focus(): B's focus event comes with e.window == B", #got)
check(a_loses, "... and A's loss of focus with e.window == A", #got)
local e = gfx.wait(50)
check(e.type == "timeout" and e.window == nil, "a timeout has no window", e.type)

a:close()
b:focus()
focus_events()
b:close()
check(not pcall(gfx.wait, 10), "gfx.wait with no window open is an error", "")

print(ok and "gfxwaittest: all passed" or "gfxwaittest: FAILED")
os.exit(ok and 0 or 1)
