-- gfxpadtest.lua - boot self-test of the game pads in the gfx module (gfx
-- 1.8): gfx.pads, gfx.pad and gfx.rumble against inputd's pad service.
--
-- It needs no pad: a pad that is not there gives nil, and rumble says why
-- it could not. With a real pad plugged in (a VM with a pad handed to it),
-- each listed pad is read and checked for the shape of its state, and one
-- that can rumble rumbles for a moment. (padtest checks the service itself
-- with a fake pad.)

local gfx = require "gfx"
local ok = true

local function check(cond, what, got)
  print(("gfxpadtest: %s %s (got %s)"):format(cond and "PASS" or "FAIL", what, tostring(got)))
  ok = ok and cond
end

local function between(v, lo, hi) return type(v) == "number" and v >= lo and v <= hi end

check(tonumber(gfx._VERSION) >= 1.8, "gfx version 1.8 or later", gfx._VERSION)
local pads = gfx.pads()
check(type(pads) == "table", "gfx.pads gives a list", type(pads))
check(gfx.pad(4000) == nil, "a pad that is not there reads as nil", gfx.pad(4000))
local r, why = gfx.rumble(4000, 1, 1, 100)
check(r == nil and why == "no such pad", "no rumble for it, and why", why)
check(not pcall(gfx.pad), "gfx.pad without an id is an error", "")

for __, p in ipairs(pads) do
  local tag = ("pad %d '%s' (%s)"):format(p.id, p.name, p.type)
  check(type(p.id) == "number" and type(p.name) == "string" and type(p.type) == "string"
        and type(p.standard) == "boolean" and type(p.rumble) == "boolean"
        and p.buttons >= 0 and p.axes >= 0, tag .. ": listed with its fields", p.vendor)
  local st = gfx.pad(p.id)
  check(type(st) == "table" and type(st.buttons) == "table" and type(st.axes) == "table",
        tag .. ": its state", st)
  if st then
    local axes_ok = true
    for __, v in ipairs(st.axes) do axes_ok = axes_ok and between(v, -1, 1) end
    check(axes_ok and #st.buttons == p.buttons and type(st.up) == "boolean",
          tag .. ": buttons, axes -1..1, the hat", #st.buttons)
    if p.standard then
      check(type(st.a) == "boolean" and type(st.start) == "boolean" and type(st.misc) == "boolean"
            and between(st.lx, -1, 1) and between(st.ry, -1, 1)
            and between(st.lt, 0, 1) and between(st.rt, 0, 1),
            tag .. ": the standard names, sticks -1..1, triggers 0..1", st.lt)
      -- nobody touches the pads at boot: a trigger at rest reads 0, not half way
      check(st.lt < 0.1 and st.rt < 0.1, tag .. ": the triggers at rest read 0", st.lt)
    else
      check(st.a == nil and st.lx == nil, tag .. ": no standard names on a raw pad", st.a)
    end
  end
  if p.rumble then
    check(gfx.rumble(p.id, 0.4, 0.4, 300) == true, tag .. ": rumbles", "")
    check(gfx.rumble(p.id, 0, 0) == true, tag .. ": and stops", "")
  end
end
print(("gfxpadtest: %d pad(s) plugged in"):format(#pads))

print(ok and "gfxpadtest: all passed" or "gfxpadtest: FAILED")
os.exit(ok and 0 or 1)
