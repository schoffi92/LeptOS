-- runnertest: lua --test itself, on a project whose tests fail on purpose
-- (share/luafail): what it reports, and its exit status.
--   lua /apps/tests/share/luapack/runnertest.lua
local ok = true
local function check(cond, what, got)
  print(("runnertest: %s %s%s"):format(cond and "PASS" or "FAIL", what, cond and "" or (" (got " .. tostring(got) .. ")")))
  ok = ok and cond
end
local p = io.popen("/bin/lua --test /apps/tests/share/luafail 2>&1")
local out = p:read("a")
local good, how, code = p:close()
check(not good and code == 1, "exit status 1 when a case failed", code)
check(out:find("fail_test: PASS this one passes", 1, true), "a passing case", out)
check(out:find("fail_test: FAIL a wrong value\n    /apps/tests/share/luafail/tests/fail_test.lua:6: value: got 2, want 3", 1, true),
      "a wrong value: where, and what differed", out)
check(out:find("fail_test: FAIL an error in the code\n    /apps/tests/share/luafail/tests/fail_test.lua:7: attempt to index", 1, true),
      "an error: the line and the message")
check(out:find("fail_test: FAIL raises, but nothing is raised\n    /apps/tests/share/luafail/tests/fail_test.lua:8: no error", 1, true),
      "test.raises without an error")
check(out:find("fail_test: PASS near enough", 1, true), "test.near")
check(out:find("broken_test: FAIL cannot be loaded", 1, true), "a file that is not Lua")
check(out:find("lua --test: 2 file(s), 2 case(s) passed, 4 failed", 1, true), "the summary", out:match("lua %-%-test:[^\n]*"))
p = io.popen("/bin/lua --test /apps/tests/share/luafail fail_test.lua nothere_test.lua 2>&1")
out = p:read("a"); p:close()
check(out:find("nothere_test: FAIL cannot be loaded", 1, true) and out:find("2 file(s)", 1, true), "files named on the command line")
p = io.popen("/bin/lua --test /apps/tests/share 2>&1")
out = p:read("a")
good, how, code = p:close()
check(code == 1 and out:find("no tests in", 1, true), "a folder without tests", out)
print(ok and "runnertest: all checks passed" or "runnertest: FAILED")
os.exit(ok and 0 or 1)
