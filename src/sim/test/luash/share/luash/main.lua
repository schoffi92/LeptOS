-- luash: LeptOS's own shell in a Terminal, in the LeptOS simulator
-- (make sim-check). The app starts sh on its terminal (os.execute), as a
-- Lua app on LeptOS would; driver.txt types commands into it.
print("LeptOS's sh, started from Lua:")
local ok, how, code = os.execute("sh")
print(("sh ended: %s %s %s"):format(tostring(ok), how, code))
