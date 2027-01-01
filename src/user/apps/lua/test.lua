-- test.lua - require "test": unit tests for Lua packs (docs/lua_api.md).
--
-- Compiled into /bin/lua (luaapp.c, tools/lua2c.sh); this file is the source.
--
-- A pack keeps its tests in tests/*.lua; `lua --test <pack folder>` runs
-- each file in a fresh Lua (the pack's modules on package.path, as with
-- --pack), every case in it, and prints what failed:
--
--   local test = require "test"
--   local view = require "view"           -- the pack's src/view.lua
--
--   test.case("fits a big picture", function()
--       local v = view.new(function() return 800, 600 end)
--       v:set_image(1600, 1200)
--       test.eq(v:cur_scale(), 0.5)
--   end)
--
--   test.case(name, fn)          a case: fn runs under pcall, in order
--   test.ok(cond [, what])       cond must be true
--   test.eq(got, want [, what])  equal; tables by their contents (diff)
--   test.near(got, want [, eps]) numbers within eps (1e-9)
--   test.raises(fn [, text])     fn must raise an error (containing text)
--   test.fail(what)              fail here
--
-- A failure names the line in the test file and what differed:
--   view_test: FAIL zoom keeps the point
--       tests/view_test.lua:14: .cx: got 160, want 150

local test = { _VERSION = "1.0" }          -- = LUAMOD_TEST_VERSION (luamods.h)

test._DOC = {
    "require \"test\": unit tests, run by lua --test <pack>",
    case = "case(name, fn): a case; fn runs on its own, in order",
    eq = "eq(got, want [, what]): equal, tables by their contents",
    ok = "ok(cond [, what]): cond is true",
    near = "near(got, want [, eps]): numbers within eps (1e-9)",
    raises = "raises(fn [, text]): fn raises an error (containing text)",
    fail = "fail([what]): fails here",
    run_file = "run_file(path [, label]): runs one file's cases (lua --test does)",
}

local cases = {}                           -- { name =, fn = } of the file being run

function test.case(name, fn)
    assert(type(name) == "string" and type(fn) == "function", "test.case(name, function)")
    cases[#cases + 1] = { name = name, fn = fn }
end

-- A failure: a table, so the runner tells it from an error in the code
-- under test (both fail the case; an error also shows where it came from).
local FAILURE = {}

local function fail_at(level, msg, what)
    local info = debug.getinfo(level + 1, "Sl")
    local where = info and info.currentline and info.currentline > 0
        and (info.short_src .. ":" .. info.currentline .. ": ") or ""
    error(setmetatable({ text = where .. (what and (what .. ": ") or "") .. msg }, FAILURE), 0)
end

function test.fail(what) fail_at(2, what or "failed") end

function test.ok(cond, what)
    if not cond then fail_at(2, "not true", what) end
end

--[[
  diff(got, want, path, seen) -> nil | string: where got and want first
  differ, as one line "<path>: got <x>, want <y>"; nil if they are equal.

  - Not tables: the same type and ==. 2 and 2.0 are equal; 1 and "1" are
    not, and the line gives both types.
  - Tables: by their contents, as deep as they go. Keys are walked in a
    fixed order (numbers, then strings, then any others by tostring), so
    the difference reported is always the same one. A key only in want
    is "missing", one only in got "not wanted".
  - path: "" at the top ("value" in the line), then [1], .name or
    ["two words"] for each step down.
  - seen[got] = want while a pair of tables is being compared: met again
    (a table inside itself), the pair counts as equal.
]]
local function show(v)
    if type(v) == "string" then
        local s = string.format("%q", v)
        if #s > 42 then s = s:sub(1, 40) .. "...\"" end
        return s
    elseif type(v) == "table" then
        return "a table"
    end
    return tostring(v)
end

local function show_type(v)
    local t = type(v)
    return (t:match("^[aeiou]") and "an " or "a ") .. t
end

local function step(path, k)
    if type(k) == "number" then return path .. "[" .. tostring(k) .. "]" end
    if type(k) == "string" and k:match("^[%a_][%w_]*$") then return path .. "." .. k end
    if type(k) == "string" then return path .. "[" .. string.format("%q", k) .. "]" end
    return path .. "[" .. tostring(k) .. "]"
end
local function rank(k) local t = type(k); return t == "number" and 1 or t == "string" and 2 or 3 end
local function before(a, b)
    local ra, rb = rank(a), rank(b)
    if ra ~= rb then return ra < rb end
    if ra == 3 then return tostring(a) < tostring(b) end
    return a < b
end
local function diff(got, want, path, seen)
    path = path or ""
    seen = seen or {}
    local where = path == "" and "value" or path
    if type(got) ~= type(want) then
        return where .. ": got " .. show(got) .. " (" .. show_type(got) .. "), want " .. show(want) .. " (" .. show_type(want) .. ")"
    end
    if type(got) ~= "table" then
        if got == want then return nil end
        return where .. ": got " .. show(got) .. ", want " .. show(want)
    end
    if seen[got] == want then return nil end
    seen[got] = want
    local keys, has = {}, {}
    for k in pairs(want) do if not has[k] then has[k] = true; keys[#keys + 1] = k end end
    for k in pairs(got) do if not has[k] then has[k] = true; keys[#keys + 1] = k end end
    table.sort(keys, before)
    for _k, k in ipairs(keys) do
        local p = step(path, k)
        local g, w = got[k], want[k]
        local d
        if g == nil then d = p .. ": missing, want " .. show(w)
        elseif w == nil then d = p .. ": got " .. show(g) .. ", not wanted"
        else d = diff(g, w, p, seen) end
        if d then seen[got] = nil; return d end
    end
    seen[got] = nil
    return nil
end

test._diff = diff                          -- for difftest
test._show, test._show_type = show, show_type

function test.eq(got, want, what)
    local d = diff(got, want)
    if d then fail_at(2, d, what) end
end

function test.near(got, want, eps, what)
    eps = eps or 1e-9
    if type(got) ~= "number" or type(want) ~= "number" or math.abs(got - want) > eps then
        fail_at(2, ("got %s, want %s (within %s)"):format(show(got), show(want), tostring(eps)), what)
    end
end

function test.raises(fn, text, what)
    local good, err = pcall(fn)
    if good then fail_at(2, "no error", what) end
    if text and not tostring(err):find(text, 1, true) then
        fail_at(2, ("the error %s does not say %s"):format(show(tostring(err)), show(text)), what)
    end
end

-- ---------------------------------------------------------------------------
-- The runner: lua --test (main.c) calls this once per file, each in a
-- fresh Lua. Prints a line per case; returns the cases passed and failed.
-- ---------------------------------------------------------------------------
-- What a failed case prints: a failure's text, or an error with its
-- traceback down to the case (the runner's own calls left out).
local function message(err)
    if getmetatable(err) == FAILURE then return err.text end
    local tb = debug.traceback(tostring(err), 2)
    local cut = tb:find("\n[^\n]*xpcall")
    if cut then tb = tb:sub(1, cut - 1) end
    tb = tb:gsub("\n[^\n]*%[C%]: in %?", "")
    return tb
end

function test.run_file(path, label)
    label = label or path:match("([^/]+)%.lua$") or path
    cases = {}
    local chunk, err = loadfile(path)
    if not chunk then
        print(label .. ": FAIL cannot be loaded\n    " .. tostring(err))
        return 0, 1
    end
    local good, lerr = xpcall(chunk, message)
    if not good then
        print(label .. ": FAIL the file itself\n    " .. tostring(lerr))
        return 0, 1
    end
    if #cases == 0 then
        print(label .. ": FAIL no test.case in it")
        return 0, 1
    end
    local passed, failed = 0, 0
    for _k, c in ipairs(cases) do
        local ok, cerr = xpcall(c.fn, message)
        if ok then
            passed = passed + 1
            print(label .. ": PASS " .. c.name)
        else
            failed = failed + 1
            print(label .. ": FAIL " .. c.name .. "\n    " .. tostring(cerr):gsub("\n", "\n    "))
        end
    end
    return passed, failed
end

return test
