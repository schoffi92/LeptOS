-- hello.lua - a first Lua script on LeptOS.
--
-- Run it from the shell:   lua /hello.lua
--                          lua /hello.lua Ada Linus Grace
--
-- The names on the command line arrive as `...` (and in the table `arg`).

local names = {...}
if #names == 0 then
  names = {"world"}
end

for i, name in ipairs(names) do
  -- ESC [ 1 ; 9x m: bold, bright colour x; ESC [ 0 m: back to normal.
  io.write(string.format("\27[1;9%dmHello, %s!\27[0m\n", i % 6 + 1, name))
end

local squares = {}
for i = 1, 10 do
  squares[i] = i * i
end
print("Squares: " .. table.concat(squares, " "))

local function fib(n)
  if n < 2 then return n end
  return fib(n - 1) + fib(n - 2)
end
-- fib(27) makes about 630,000 calls: enough to measure (the clock moves in
-- steps of 10 ms).
local start = os.clock()
local f = fib(27)
print(string.format("fib(27) = %d, computed in %.2f s", f, os.clock() - start))

print(_VERSION .. " on LeptOS")
