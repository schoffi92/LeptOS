-- fail_test: a project whose cases fail on purpose; runnertest checks what
-- lua --test /apps/tests/share/luafail reports and its exit status.
local test = require "test"

test.case("this one passes", function() test.eq(1 + 1, 2) end)
test.case("a wrong value", function() test.eq(1 + 1, 3) end)
test.case("an error in the code", function() local t = nil; return t.x end)
test.case("raises, but nothing is raised", function() test.raises(function() end) end)
test.case("near enough", function() test.near(0.1 + 0.2, 0.3) end)
