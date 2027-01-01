/*
 * luatest - Lua (third_party/lua, a static library) on LeptOS.
 *
 * Runs a Lua script, embedded below, that checks the language and the
 * standard libraries we build: numbers, strings and patterns, tables,
 * closures, coroutines, errors, metatables, load, utf8, os and io (a file
 * written, read back and removed).
 *
 * Then the limits, which must end in a Lua error and never in a crash:
 * deep nesting in the parser, C calls nested too deeply, a pattern that
 * recurses too much, Lua recursion that never ends, and a string too big
 * for memory. Lua's C code recurses, so this app asks for a 256 KiB stack
 * (posix_stack_size) instead of the 16 KiB every process gets; at the end
 * it reports how much of it the deepest case really used.
 */

#include <stdio.h>
#include <stdlib.h>

#include "lauxlib.h"
#include "lua.h"
#include "lualib.h"
#include "posix.h"

const size_t posix_stack_size = 256 * 1024;

static const char script[] =
    "local failures = 0\n"
    "local function check(ok, what)\n"
    "  if not ok then print('FAILED: ' .. what); failures = failures + 1 end\n"
    "end\n"

    /* Numbers: integers and floats are different types. */
    "check(_VERSION == 'Lua 5.5', 'version ' .. _VERSION)\n"
    "check(7 // 2 == 3 and 7 / 2 == 3.5, 'integer and float division')\n"
    "check(math.type(1) == 'integer' and math.type(1.0) == 'float', 'math.type')\n"
    "check(math.maxinteger + 1 == math.mininteger, 'integers wrap around')\n"
    "check(tostring(0.1) == '0.1' and tostring(1e100) == '1e+100', 'float to string')\n"
    "check(tonumber('0x10') == 16 and tonumber('  12  ') == 12, 'tonumber')\n"
    "check(tonumber('1e3') == 1000.0 and tonumber('z') == nil, 'tonumber 2')\n"
    "check(math.abs(math.sin(math.pi / 2) - 1) < 1e-12 and math.sqrt(2) > 1.414, 'math')\n"
    "check(string.format('%a', 1.0) == '0x1p+0', 'format %a: ' .. string.format('%a', 1.0))\n"

    /* Strings and patterns. */
    "check(string.format('%d %s %.3f', 42, 'x', math.pi) == '42 x 3.142', 'format')\n"
    "check(('hello world'):gsub('o', '0') == 'hell0 w0rld', 'gsub')\n"
    "check(select(2, ('a,b,,c'):gsub(',', ',')) == 3, 'gsub count')\n"
    "local k, v = ('key = value'):match('^(%w+)%s*=%s*(%w+)$')\n"
    "check(k == 'key' and v == 'value', 'match captures')\n"
    "local words = {}\n"
    "for w in ('one two  three'):gmatch('%S+') do words[#words + 1] = w end\n"
    "check(#words == 3 and words[3] == 'three', 'gmatch')\n"
    "check(('abc'):rep(3, '-') == 'abc-abc-abc' and ('Lua'):upper() == 'LUA', 'rep, upper')\n"
    "check(('%5.1f|'):format(3.14159) == '  3.1|', 'width and precision')\n"

    /* Tables. */
    "local t = {5, 2, 8, 1, 9}\n"
    "table.sort(t)\n"
    "check(table.concat(t, ' ') == '1 2 5 8 9', 'sort, concat')\n"
    "table.sort(t, function(a, b) return a > b end)\n"
    "check(t[1] == 9 and #t == 5, 'sort with a comparator')\n"
    "table.insert(t, 1, 0); table.remove(t)\n"
    "check(t[1] == 0 and #t == 5, 'insert, remove')\n"
    "local n = 0\n"
    "for _ in pairs({a = 1, b = 2, c = 3}) do n = n + 1 end\n"
    "check(n == 3, 'pairs')\n"
    "check(select('#', table.unpack({1, 2, 3})) == 3, 'unpack')\n"

    /* Closures and coroutines. */
    "local function counter() local c = 0; return function() c = c + 1; return c end end\n"
    "local c1, c2 = counter(), counter()\n"
    "c1(); c1()\n"
    "check(c1() == 3 and c2() == 1, 'closures keep their own upvalues')\n"
    "local gen = coroutine.wrap(function() for i = 1, 3 do coroutine.yield(i * i) end end)\n"
    "check(gen() == 1 and gen() == 4 and gen() == 9, 'coroutines')\n"
    "local co = coroutine.create(function(a) local b = coroutine.yield(a + 1); return b * 2 end)\n"
    "local _, r1 = coroutine.resume(co, 1)\n"
    "local _, r2 = coroutine.resume(co, 10)\n"
    "check(r1 == 2 and r2 == 20 and coroutine.status(co) == 'dead', 'resume and yield values')\n"

    /* Errors. */
    "local ok, e = pcall(error, {code = 7})\n"
    "check(not ok and type(e) == 'table' and e.code == 7, 'error with a table')\n"
    "ok, e = pcall(function() local x = nil; return x.field end)\n"
    "check(not ok and e:find('attempt to index'), 'runtime error message: ' .. tostring(e))\n"
    "ok, e = xpcall(function() error('boom') end, function(m) return 'handled: ' .. m end)\n"
    "check(not ok and e:find('handled:') and e:find('boom'), 'xpcall handler')\n"

    /* Metatables. */
    "local V = {}\n"
    "V.__index = V\n"
    "V.__add = function(a, b) return setmetatable({x = a.x + b.x}, V) end\n"
    "V.__tostring = function(v) return 'V(' .. v.x .. ')' end\n"
    "function V.double(v) return v.x * 2 end\n"
    "local s = setmetatable({x = 1}, V) + setmetatable({x = 2}, V)\n"
    "check(tostring(s) == 'V(3)' and s:double() == 6, 'metatables')\n"

    /* load, goto, utf8. */
    "check(load('return 1 + 1')() == 2, 'load')\n"
    "local f, msg = load('return +')\n"
    "check(f == nil and msg:find('unexpected symbol'), 'load reports syntax errors')\n"
    "local sum = 0\n"
    "for i = 1, 10 do if i % 2 == 0 then goto continue end; sum = sum + i; ::continue:: end\n"
    "check(sum == 25, 'goto')\n"
    "check(utf8.char(72, 228, 8364) == 'H\\xC3\\xA4\\xE2\\x82\\xAC' and utf8.len('H\\xC3\\xA4') == 2, 'utf8')\n"

    /* os and io: the clock, the environment, a file on the drive. */
    "check(type(os.time()) == 'number' and os.clock() >= 0, 'os.time, os.clock')\n"
    "check(os.getenv('NO_SUCH_VARIABLE') == nil, 'os.getenv')\n"
    "local name = '/tmp/luatest.txt'\n"
    "local out = assert(io.open(name, 'w'))\n"
    "out:write('first line\\n', 42, '\\n', 3.5, '\\n')\n"
    "out:close()\n"
    "local lines = {}\n"
    "for line in io.lines(name) do lines[#lines + 1] = line end\n"
    "check(#lines == 3 and lines[1] == 'first line' and lines[2] == '42', 'io write, io.lines')\n"
    "local inp = assert(io.open(name))\n"
    "local first, num = inp:read('l', 'n')\n"
    "inp:close()\n"
    "check(first == 'first line' and num == 42, 'read formats')\n"
    "check(os.remove(name) == true, 'os.remove')\n"
    "local none, err = io.open(name)\n"
    "check(none == nil and err:find('No such file'), 'opening a removed file: ' .. tostring(err))\n"
    /* os.rename. Replacing an existing file (the atomic swap a safe save
       relies on), renaming to a fresh name, and failing cleanly. */
    "local af = assert(io.open('/tmp/a', 'w')); af:write('old'); af:close()\n"
    "local bf = assert(io.open('/tmp/b', 'w')); bf:write('new'); bf:close()\n"
    "check(os.rename('/tmp/b', '/tmp/a') == true, 'os.rename replaces a file')\n"
    "local rf = assert(io.open('/tmp/a')); local body = rf:read('a'); rf:close()\n"
    "check(body == 'new', 'rename put the new contents in place: ' .. tostring(body))\n"
    "check(io.open('/tmp/b') == nil, 'the replaced-from name is gone')\n"
    "check(os.rename('/tmp/a', '/tmp/c') == true, 'os.rename to a fresh name')\n"
    "check(io.open('/tmp/a') == nil, 'the renamed-from name is gone')\n"
    "local cf = assert(io.open('/tmp/c')); check(cf:read('a') == 'new', 'the renamed file keeps its contents'); cf:close()\n"
    "check(os.remove('/tmp/c') == true, 'clean up the renamed file')\n"
    "local ok, rerr = os.rename('/tmp/does-not-exist', '/tmp/x')\n"
    "check(ok == nil and type(rerr) == 'string', 'renaming a missing file fails cleanly')\n"
    /* io.popen and os.execute: a command line through /bin/sh -c (libc's
       popen and system), its exit status as Lua reads it. */
    "local pp = assert(io.popen('echo from the shell; echo two'))\n"
    "check(pp:read('l') == 'from the shell' and pp:read('l') == 'two' and pp:read('l') == nil, 'io.popen reads the output')\n"
    "local pok, pwhat, pcode = pp:close()\n"
    "check(pok == true and pwhat == 'exit' and pcode == 0, 'closing it: true, exit, 0')\n"
    "pok, pwhat, pcode = io.popen('exit 5'):close()\n"
    "check(pok == nil and pwhat == 'exit' and pcode == 5, 'a failing command: nil, exit, 5: ' .. tostring(pcode))\n"
    "local pw = assert(io.popen('cat > /tmp/popen-lua', 'w')); pw:write('into a command\\n'); pw:close()\n"
    "local pr = assert(io.open('/tmp/popen-lua')); check(pr:read('a') == 'into a command\\n', 'io.popen writes its input'); pr:close()\n"
    "os.remove('/tmp/popen-lua')\n"
    "check(os.execute() == true, 'os.execute(): there is a shell')\n"
    "pok, pwhat, pcode = os.execute('exit 3')\n"
    "check(pok == nil and pwhat == 'exit' and pcode == 3, 'os.execute: exit 3')\n"
    "check(os.execute('test -d /bin') == true, 'os.execute: true for success')\n"
    "check(select(2, pcall(io.popen, 'ls', 'rw')):find('invalid mode'), 'io.popen: a bad mode')\n"

    /* Garbage collection. */
    "local before = collectgarbage('count')\n"
    "do local junk = {} for i = 1, 20000 do junk[i] = {i} end end\n"
    "collectgarbage()\n"
    "check(collectgarbage('count') < before + 100, 'garbage is collected')\n"

    /* The limits: each must be a Lua error, not a crash. */
    "f, msg = load(string.rep('(', 1000) .. '1' .. string.rep(')', 1000))\n"
    "check(f == nil and msg:find('overflow'), 'deep nesting refused: ' .. tostring(msg))\n"
    "local function nest() local _, m = pcall(nest); return m end\n"
    "msg = nest()\n"
    "check(type(msg) == 'string' and msg:find('stack overflow'), 'C calls too deep: ' .. tostring(msg))\n"
    "ok, msg = pcall(string.find, string.rep('a', 400), string.rep('a?', 400))\n"
    "check(not ok and msg:find('too complex'), 'pattern too complex: ' .. tostring(msg))\n"
    "local function down(k) if k == 0 then return 0 end return 1 + down(k - 1) end\n"
    "check(down(10000) == 10000, 'Lua recursion 10000 deep')\n"
    "local function forever(k) return 1 + forever(k + 1) end\n"
    "ok, msg = pcall(forever, 1)\n"
    "check(not ok and msg:find('stack overflow'), 'endless Lua recursion: ' .. tostring(msg))\n"
    "ok, msg = pcall(string.rep, 'x', 1 << 40)\n"
    "check(not ok and msg:find('memory'), 'a string too big for memory: ' .. tostring(msg))\n"

    "return failures\n";

int main(void)
{
    lua_State *L = luaL_newstate();
    if (!L) {
        printf("FAILED: luaL_newstate (no memory)\n");
        return 1;
    }
    luaL_openlibs(L);

    int failures;
    if (luaL_loadbuffer(L, script, sizeof(script) - 1, "=luatest") != LUA_OK ||
        lua_pcall(L, 0, 1, 0) != LUA_OK) {
        printf("FAILED: the script stopped: %s\n", lua_tostring(L, -1));
        failures = 1;
    } else {
        failures = (int)lua_tointeger(L, -1);
    }
    lua_close(L);

    size_t used = posix_stack_used(), total = posix_stack_total();
    if (failures)
        printf("%d Lua check(s) FAILED\n", failures);
    else
        printf("all Lua checks passed (%s; C stack: %zu of %zu KiB used)\n", LUA_RELEASE,
               (used + 1023) / 1024, total / 1024);
    return failures ? 1 : 0;
}
