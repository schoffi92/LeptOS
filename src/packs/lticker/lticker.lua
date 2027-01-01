-- lticker: the example Lua daemon (docs/daemons.md), ticker's twin.
--
-- The daemon manager runs it (pkg install /lticker.lapp); what it logs
-- is in `daemon log lticker`. Its one argument is the seconds between
-- ticks (the manifest says 5). The script only defines the events: the
-- daemon loop starts when it has ended.

local daemon = require "daemon"

local every = tonumber(arg[1]) or 10
local ticks = 0
local started

local function tick()
  ticks = ticks + 1
  daemon.log(string.format("tick %d (up %ds)", ticks, os.time() - started))
end

function daemon.on_start()
  started = os.time()
  daemon.log(string.format("on_start: daemon '%s', a tick every %ds", daemon.name(), every))
  daemon.every(every * 1000, tick)
end

function daemon.on_pause()
  daemon.log(string.format("on_pause: %d tick(s) so far; frozen until resumed", ticks))
end

function daemon.on_resume()
  daemon.log(string.format("on_resume: going on from tick %d", ticks))
end

function daemon.on_stop()
  daemon.log(string.format("on_stop: %d tick(s) in all, goodbye", ticks))
end
