#!/bin/sh
# ui2c.sh FILE.ui NAME - print FILE.ui as a C string constant called NAME.
#
# For programs that build their window from a Qt Designer form: the .ui stays
# a separate file you can open in Designer, and the program gets its text
# compiled in (no file to find at run time). Every line becomes one C string
# literal ending in \n; backslashes and double quotes are escaped. Comment
# lines (from a line with <!-- to one with -->, or one line holding both) are
# left out: the program may fill {{key}} placeholders in it, and a comment may
# mention them freely. (A sed range looks for its end on the lines after its
# start, so a one-line comment is deleted first, on its own.)
set -e
ui=$1
name=$2
echo "/* Generated from $(basename "$ui") by tools/ui2c.sh: edit the .ui, not this. */"
echo "static const char *const $name ="
# Designer on Windows saves CRLF lines: the CR goes, it is not part of the form.
sed -e 's/\r$//' -e '/<!--.*-->/d' -e '/<!--/,/-->/d' -e 's/\\/\\\\/g' -e 's/"/\\"/g' -e 's/^/    "/' -e 's/$/\\n"/' "$ui"
echo "    ;"
