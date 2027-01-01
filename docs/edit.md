# The Text Editor

`edit` is the system's text editor. It is written in Lua and runs in a
terminal. The Editor icon on the desktop (or `applaunch edit file`) opens
it in a Terminal window of its own, and `edit file` in a shell runs it in
that same terminal. Files opened from Files with a text type
(`.txt .md .lua .c .h .json .sh .conf` and more: see the manifest) go to it.

Source: `src/packs/edit/edit.lua`, the `edit.lapp` pack (version 2.0).

## Keys

F1 shows them in the editor.

| Keys | What they do |
|---|---|
| arrows, Home, End, PgUp, PgDn | move. Home goes to the first non-blank, then to the very start |
| Ctrl+Left / Ctrl+Right | a word back / on |
| Ctrl+Home / Ctrl+End | the start / the end of the text |
| Shift + any of those | select |
| Ctrl+A | select all; Escape: no selection |
| Ctrl+C / Ctrl+X / Ctrl+V | copy / cut / paste. With nothing selected, Ctrl+C and Ctrl+X take the whole line, and it pastes back in above the cursor's line |
| Ctrl+Z / Ctrl+Y | undo / redo |
| Tab / Shift+Tab | indent (spaces to the next stop of 4, or a tab if the file indents with tabs); with lines selected: each line in / out |
| Enter | a new line with the same indent |
| Ctrl+F | find; in the question Ctrl+T switches matching case on and off |
| F3 / Shift+F3 | the next / previous match, round the end of the text |
| Ctrl+R | replace: what, then with what, then at each match (y)es, (n)o, (a)ll, (q)uit |
| Ctrl+G | go to a line, or `line:column` |
| Ctrl+L | line numbers on / off |
| Ctrl+S / F12 | save / save as (the Save dialog) |
| Ctrl+O | open another file (the Open dialog) |
| Ctrl+P | print the text, as it is now (`printing.md`) |
| Ctrl+Q | quit. With unsaved changes it asks for a second Ctrl+Q; Ctrl+O does the same |

The status bar shows the file's name, `*` when it has changes not saved,
the language, the line and column, and the number of lines.

## Colours

The file's name picks the colours: Lua (`.lua`), C (`.c .h .cc .cpp
.hpp`), shell (`.sh .bash`, or a `#!...sh` first line), Markdown (`.md`)
and JSON (`.json`). Keywords, strings, numbers, comments, the
preprocessor, `$variables`, Markdown headings, code and links each have a
colour. Comments and strings that run over several lines (C `/* */`, Lua
`--[[ ]]` and `[[ ]]`, Markdown code fences) are followed from the top of
the file, and only the lines after a change are worked out again.

## How it works

- **One change**: every edit (typing, deleting, pasting, indenting,
  replacing) is "the text from here to there becomes this". The undo list
  keeps what each change took out and put in. Undo does it the other way,
  redo again. Characters typed one after another join into one change up
  to the next space, so undo takes back a word at a time; a Replace All or
  an indent of many lines undoes in one step. The last 2000 steps are
  kept, a Replace All counting as one.
- **Changed or not**: the file counts as changed when the last change is
  not the one it was saved at, so undoing back to the save clears the `*`.
- **Clipboard**: the editor keeps what was copied itself, of any length,
  and also puts it on the system clipboard when it fits (4096 bytes, through
  `sys.setclipboard`), so most pieces paste into other programs. Ctrl+V
  takes the system clipboard's text when another program put something new
  there.
- **Keys with modifiers**: a terminal program normally gets no Shift+Up or
  F-keys. The editor asks the Terminal for them with `term.keys(true)`
  (`ESC [ ? 2027 h`); the Terminal then sends them as xterm does
  (`ESC [ 1 ; 2 A`). The shell, `less` and Links do not ask, so they see the
  keys as before. See `lua_api.md`, the `term` module.
- **Text**: lines are UTF-8. A character is one cell, a tab runs to the next
  stop of 4. Files with CRLF line ends load as plain lines; saving writes
  `\n` line ends and a final newline.
- **Saving** is crash-safe (`sys.savefile`): the text goes to `file.part`,
  which then takes the file's place in one step. A full disk leaves the old
  file, and the text still counts as changed. The file keeps its mode and
  owner, and a link stays a link.
- **Closing the window**: while there are unsaved changes the editor tells
  the Terminal (`ESC [ ? 2028 h`, `l` when they are saved), which asks
  before it closes. Any terminal program may do the same.

## The test

`lua /apps/edit/share/edit/edit.lua --test` checks the editing without a
terminal: typing, UTF-8, undo and redo, selection, copy, cut and paste,
words, indenting, tabs, find (case, backward, round the end), replace,
go to line, the colours of each language, loading, saving and the changed
mark, and the key names `term.readkey` gives for what the Terminal sends.
The boot tests run it (`tests.list`); it prints `edit: all checks passed`.
