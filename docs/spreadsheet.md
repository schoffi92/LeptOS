# Spreadsheet

**Spreadsheet** (`sheet`, a pack) makes tables that calculate, and opens and
saves the files of Excel (`.xlsx`), LibreOffice (`.ods`) and plain tables
(`.csv`). Files opens all three with it. The formulas, the formats and the
files are `libsheet.so`'s (`docs/sheet.md`); the program is the window
around it, in C on MGF.

## Typing

Type into a cell; Enter goes down, Tab to the right, and Enter after some
Tabs to the start of the next line. Numbers, dates, times, percents and
amounts are understood as they are written in the system's language, and
the cell keeps the look: `12.5%`, `2026-12-30`, `9:15`.

What begins with `=` is a formula. While it is written:

- arrows and clicks put in the cell they point at, dragging a range,
  the sheets' tabs a cell of another sheet; each reference has a colour,
  and its cells a frame of the same one;
- F4 turns `A1` into `$A$1`, `A$1`, `$A1`;
- functions that begin like the word being typed are listed: Up and Down
  choose, Tab takes one. Inside its brackets the arguments are told;
- missing brackets at the end are added. A formula that cannot be
  understood stays in the cell's editor, with the reason.

F2 or a double click changes what is in a cell; the arrows then move in the
text (F2 changes between the two ways). Alt+Enter begins a new line.

Function names are the English ones in every language, and so are their
descriptions in the list.

## Keys

| Keys | |
|---|---|
| Ctrl+N, O, S, Shift+S | new, open, save, save as |
| Ctrl+E | export as PDF |
| Ctrl+P | print |
| Ctrl+Z, Ctrl+Y | undo, redo: everything, also on other sheets |
| Ctrl+X, C, V; Ctrl+Shift+V | cut, copy, paste; paste values without formulas and looks |
| Ctrl+D, Ctrl+R | the first row or column of the selection over the rest |
| Ctrl and an arrow | to the last filled cell that way, or the next one |
| Shift and any of these | select as far as there |
| Ctrl+Home, Ctrl+End | the first cell, the last used one |
| Ctrl+Space, Shift+Space, Ctrl+A | the whole column, row, sheet |
| Ctrl+B, I, U, Ctrl+1 | bold, italic, underlined; all looks of a cell |
| Ctrl+; and Ctrl+Shift+; | today's date, the time |
| Alt+= | the sum of the numbers above, or on the left |
| Ctrl+F, F3, Shift+F3 | find and replace; the next one, the one before |
| Ctrl+G or F5 | go to: a cell, a range or a name |
| Ctrl+Page Up, Down | the sheet before, the next one |
| Ctrl+Shift+L, Alt+Down | filter; the list on a column's header |
| Ctrl and +, -, 0 or the wheel | zoom |

## With the mouse

- The small square at the selection's corner **fills** what it is dragged
  over: numbers and dates go on by their steps, formulas follow, the rest
  is repeated.
- The selection's **edge** moves the cells; formulas that mean them follow.
- The line between two headers sets a column's width or a row's height; a
  double click makes it as wide or high as needed. Rows without a height
  of their own are always as high as needed.
- A **chart** is moved and sized by its frame, and changed with a double
  click. Columns, bars, lines, areas, pie, and dots for pairs of numbers;
  several series side by side, on top of each other, or as parts of 100%.
- The **tabs** at the bottom are the sheets: a double click renames one,
  dragging moves it, the right button has the rest.

The box on the left of the formula bar takes a cell to go to, or a name:
a new name is given to the selected cells and can then be used in formulas.

## Files

- **What a file has and Spreadsheet does not** (pictures, comments,
  conditional formats, pivot tables, macros...) is lost when it is saved.
  Before the first save over such a file the program says what that is; Save
  As keeps the old one.
- **CSV** has only values, so only the sheet shown is written, after a
  question. The separator, the character set and the numbers' style of a
  CSV file are found out when it is opened.
- A filter's hidden rows are saved as hidden rows; which values were
  chosen is not.
- A file is written beside the old one, which it replaces when complete.

The clipboard gives other programs text, 4096 bytes at most: of a bigger
range they get the first rows. In the program itself everything is copied.

## Paper

*Page Setup* has the paper, the margins, a scale or the number of pages to
fit into, rows repeated on every page, header and footer (`&P` the page,
`&N` how many, `&D` the date...). *Export as PDF* writes all sheets,
*Export This Sheet as PDF* one; the letters stay letters that can be
searched and copied. *Print* prints all sheets, or the pages
chosen (`printing.md`).

Without a window:

```
/apps/sheet/bin/sheet --pdf budget.xlsx budget.pdf
/apps/sheet/bin/sheet --convert budget.xlsx budget.ods
```

## In the source

`src/user/apps/sheet/app.h` says which file has what. The cells are drawn
by the same functions on the screen and on paper (`draw.c`, `chart.c`).
On the screen only what is in sight is drawn, and kept until something
changes; the selection and the editor lie over it.

`sheet --test` types, clicks and drags on a window that is never shown; it
runs with the boot tests.
