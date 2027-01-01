-- luapacktest: a pretend structured pack (share/luapack), run at boot as
--   lua --pack /apps/tests/share/luapack /apps/tests/share/luapack/main.lua
-- Its manifest's lua.path is { "mods", "../etc", "/lib" }: mods/ is
-- searched first, the two others are not folders of the pack and are
-- skipped, and src/ (the default) is not searched.
local ok = true
local function check(cond, what)
  print(("luapacktest: %s %s"):format(cond and "PASS" or "FAIL", what))
  ok = ok and cond
end

local top = arg[0]:match("^(.*)/[^/]*$")
check(package.path:sub(1, #top + 12) == top .. "/mods/?.lua;", "the pack's folder comes first")
local m = require "m"
check(m.where == "mods", "require finds mods/m.lua")
check((require "sub").where == "mods/sub", "and mods/sub/init.lua")
check(not pcall(require, "hidden"), "src/ is not searched when lua.path is given")
check(not package.path:find("/etc/?.lua", 1, true) and not package.path:find("//lib", 1, true)
      and not package.path:find("../", 1, true), "folders outside the pack are skipped")
print(ok and "luapacktest: all checks passed" or "luapacktest: FAILED")
os.exit(ok and 0 or 1)
