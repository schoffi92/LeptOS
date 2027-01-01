-- never_test: never runs. luamodver's manifest wants cmod 2.0 and its
-- lib/lua/cmod.so is 1.0, so lua --test refuses the pack (cmodtest checks).
local test = require "test"
test.case("never", function() test.fail("ran") end)
