-- gameluatest.lua - boot self-test of require "game" (luagame.c, libgame):
-- a pretend game (the tests pack's share/game, through LEPT_APP and
-- LEPT_APP_DIR) and a fresh HOME, both set by its launch.list line:
--   env HOME=/tmp/gameluatest LEPT_APP=gluatest LEPT_APP_DIR=/apps/tests/share/game LANG=de_DE.UTF-8 lua ...
local game = require "game"
local ok = true

local function check(cond, what, got)
  print(("gameluatest: %s %s (got %s)"):format(cond and "PASS" or "FAIL", what, tostring(got)))
  ok = ok and cond
end

check(game._VERSION == "1.0", "the module's version", game._VERSION)
check(game.unlock("hello") == nil, "before init: nothing", "")
check(game.init() == true and game.name() == "gluatest", "init from LEPT_APP", game.name())

local info = game.info()
check(info.title == "Lua-Testspiel" and info.achievements == 3 and info.unlocked == 0,
      "info: translated title, three achievements", info.title)

check(game.unlock("hello") == true, "unlock: newly", "")
check(game.unlock("hello") == false and game.unlocked("hello") == true, "unlock again", "")
local r, why = game.unlock("nope")
check(r == nil and why == "no such achievement", "an unknown id", why)

check(game.progress("five", 3) == false, "progress short of the goal", "")
check(game.progress("five", 5) == true, "the goal unlocks it", "")

local list = game.achievements()
check(#list == 3 and list[1].title == "Hallo" and type(list[1].unlocked) == "number",
      "achievements: a list, with the unlock time", list[1].title)
check(list[2].goal == 5 and list[2].progress == 5 and list[3].hidden == true and list[3].unlocked == false,
      "goal, progress, hidden, still locked", list[3].unlocked)

check(game.add_stat("jumps") == 1 and game.add_stat("jumps", 4) == 5 and game.stat("jumps") == 5,
      "add_stat", game.stat("jumps"))
check(game.max_stat("score", 10) and not game.max_stat("score", 3) and game.stat("score") == 10,
      "max_stat", game.stat("score"))
check(game.min_stat("time", 90) and game.min_stat("time", 80) and game.stat("time") == 80,
      "min_stat", game.stat("time"))
check(game.set_stat("bad name", 1) == nil, "a bad stat name", "")

local path = game.save_path("slot.txt")
local f = io.open(path, "w")
check(f ~= nil, "a save file can be written", path)
if f then f:write("saved") f:close() end
f = io.open("/tmp/gameluatest/.local/share/games/gluatest/save/slot.txt")
check(f and f:read("a") == "saved", "it is in the game's save folder", path)
if f then f:close() end

check(game.reset() == true and game.info().unlocked == 0, "reset all", game.info().unlocked)
check(game.info("no-such-game") == nil, "info of a game not installed", "")

os.execute("rm -rf /tmp/gameluatest")
print(ok and "gameluatest: all passed" or "gameluatest: FAILED")
