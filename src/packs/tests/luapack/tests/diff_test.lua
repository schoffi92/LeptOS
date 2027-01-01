-- diff_test: require "test"'s diff, the co-op piece (lua --test /apps/tests/share/luapack)
local test = require "test"
local diff = test._diff

-- These use plain assert and ==, not test.eq: they test what test.eq is built on.
local function same(got, want, line)
    if got ~= want then
        error(("diff gave %s, want %s"):format(got == nil and "nil" or string.format("%q", got),
              want == nil and "nil" or string.format("%q", want)), 2)
    end
end

test.case("equal values give nil", function()
    same(diff(1, 1), nil)
    same(diff("a", "a"), nil)
    same(diff(true, true), nil)
    same(diff(nil, nil), nil)
    same(diff(2, 2.0), nil)                       -- an integer and a float, equal
end)

test.case("different values: got and want", function()
    same(diff(1, 2), "value: got 1, want 2")
    same(diff("a", "b"), 'value: got "a", want "b"')
    same(diff(true, false), "value: got true, want false")
end)

test.case("different types say so", function()
    same(diff(1, "1"), 'value: got 1 (a number), want "1" (a string)')
    same(diff(nil, 0), "value: got nil (a nil), want 0 (a number)")
    same(diff({}, 1), "value: got a table (a table), want 1 (a number)")
end)

test.case("tables by their contents", function()
    same(diff({}, {}), nil)
    same(diff({ 1, 2, { x = "y" } }, { 1, 2, { x = "y" } }), nil)
    same(diff({ a = 1, b = { 1, 2 } }, { b = { 1, 2 }, a = 1 }), nil)
end)

test.case("paths to the first difference", function()
    same(diff({ 1, 2, 3 }, { 1, 5, 3 }), "[2]: got 2, want 5")
    same(diff({ name = "x" }, { name = "y" }), '.name: got "x", want "y"')
    same(diff({ ["two words"] = 1 }, { ["two words"] = 2 }), '["two words"]: got 1, want 2')
    same(diff({ list = { {}, { title = "a" } } }, { list = { {}, { title = "b" } } }),
         '.list[2].title: got "a", want "b"')
end)

test.case("missing and extra keys", function()
    same(diff({}, { size = 3 }), ".size: missing, want 3")
    same(diff({ extra = true }, {}), ".extra: got true, not wanted")
    same(diff({ 1 }, { 1, 2 }), "[2]: missing, want 2")
end)

test.case("keys in order: numbers, then strings", function()
    same(diff({ 9, b = 1, a = 1 }, { 8, b = 2, a = 2 }), "[1]: got 9, want 8")
    same(diff({ b = 1, a = 1 }, { b = 2, a = 2 }), ".a: got 1, want 2")
    same(diff({ [10] = 1, [2] = 1 }, { [10] = 2, [2] = 2 }), "[2]: got 1, want 2")
end)

test.case("long strings are cut", function()
    local long = string.rep("x", 100)
    local d = diff(long, "y")
    assert(d and #d < 80 and d:find("...", 1, true), "cut: " .. tostring(d))
end)

test.case("a table inside itself does not loop", function()
    local a, b = {}, {}
    a.me, b.me = a, b
    same(diff(a, b), nil)
    a.n, b.n = 1, 2
    same(diff(a, b), ".n: got 1, want 2")
end)

test.case("test.eq fails with diff's line, test.ok and test.raises", function()
    local good, err = pcall(test.eq, { 1 }, { 2 })
    assert(not good and tostring(err.text):find("[1]: got 1, want 2", 1, true), tostring(err and err.text))
    test.eq({ 1, { 2 } }, { 1, { 2 } })
    test.raises(function() error("boom") end, "boom")
    test.raises(function() test.ok(false) end)
end)
