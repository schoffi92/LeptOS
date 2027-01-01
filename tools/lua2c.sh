#!/bin/sh
# lua2c.sh FILE.lua NAME - print FILE.lua as a C string constant called NAME.
#
# For Lua modules /bin/lua carries inside it (require "app": apps/lua/app.lua,
# luaapp.c): the .lua stays the file to edit and read, and the interpreter
# gets its text compiled in, so the module always matches it and there is no
# file to install or find. Every line becomes one C string literal ending in
# \n; backslashes and double quotes are escaped, a CR before the newline is
# dropped. Lines keep their numbers, so Lua's error messages point at the
# right line of the .lua.
set -e
src=$1
name=$2
echo "/* Generated from $(basename "$src") by tools/lua2c.sh: edit the .lua, not this. */"
echo "static const char $name[] ="
sed -e 's/\r$//' -e 's/\\/\\\\/g' -e 's/"/\\"/g' -e 's/^/    "/' -e 's/$/\\n"/' "$src"
echo "    ;"
