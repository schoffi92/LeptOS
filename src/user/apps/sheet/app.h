/*
 * app.h - the parts of the Spreadsheet program (docs/spreadsheet.md).
 *
 *   sheet.c     the window, menus, commands, files
 *   grid.c      the cells on the screen: scrolling, selecting, the mouse
 *   edit.c      typing into a cell, there or in the formula bar
 *   draw.c      cells drawn with liblept2d, on the screen or on paper
 *   chart.c     charts, the same way
 *   print.c     pages, PDF
 *   dialogs.c   the dialogs
 *   filter.c    hiding the rows that do not fit
 */
#ifndef SHEET_APP_H
#define SHEET_APP_H

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gfx.h"
#include "libintl.h"
#include "mgf.h"
#include "print.h"
#include "sheet.h"
#include "textlayout.h"

#define _(s) gettext(s)
#define N_(s) (s)                       /* marked; translated where shown */
#define APP "Spreadsheet"

extern MgfWidget *win, *grid, *bar, *namebox;
extern ShBook *book;
extern ShSheet *sheet;                  /* the one shown */
extern TlFonts *fonts;
extern double zoom;                     /* 1: 96 dots an inch */
extern char path[512];                  /* "": not saved yet */

static inline int imin(int a, int b) { return a < b ? a : b; }
static inline int imax(int a, int b) { return a > b ? a : b; }

/* ---- draw.c ------------------------------------------------------------------------ */

/* Where rows and columns lie: their starts, in units (points times scale). */
struct geom {
    ShSheet *sheet;
    double *row, *col;                  /* [0..nrow], [0..ncol]: each one's start; after those all are as high as rowh */
    int nrow, ncol;
    double rowh, colw, scale;
};
/* whole: in whole units, for the screen. */
void   geom_make(struct geom *g, ShSheet *s, double scale, int whole);
void   geom_free(struct geom *g);
double geom_y(const struct geom *g, int row);
double geom_x(const struct geom *g, int col);
int    geom_row(const struct geom *g, double y);        /* the row there */
int    geom_col(const struct geom *g, double x);

#define DRAW_GRID 1                     /* grid lines */
/* The cells of r, r's corner at x, y. */
void   draw_cells(L2dCanvas *c, const struct geom *g, ShRange r, double x, double y, int flags);
/* The height a row needs for what is in it, in points. */
double needed_height(ShSheet *s, int row);
double needed_width(ShSheet *s, int col);
L2dFont *cell_font(const ShStyle *st, double *size, int *fake);
/* A line of text, its look made up where the font lacks it. align -1, 0, 1: x is its left end, middle, right end. */
double text_width(L2dFont *f, double size, const char *s);
void   draw_line(L2dCanvas *c, L2dFont *f, int fake, double size, double x, double y, int align, const char *s, uint32_t argb);
L2dFont *ui_font(int bold);

/* ---- chart.c ------------------------------------------------------------------------- */

void draw_chart(L2dCanvas *c, ShSheet *s, const ShChart *ch, double x, double y, double scale);

/* ---- print.c --------------------------------------------------------------------------- */

int draw_sheets(PrintJob *out, ShBook *b, ShSheet *only, const char *title);     /* pages; 0: none; -1 */
int count_pages(ShBook *b, ShSheet *only);
int export_pdf(ShBook *b, ShSheet *only, const char *file, const char *title);  /* only NULL: all sheets; pages, -1: failed */

/* ---- grid.c ------------------------------------------------------------------------------ */

struct view {                           /* of a sheet: what is selected and seen */
    ShSheet *sheet;
    int row, col;                       /* the current cell */
    int row1, col1, row2, col2;         /* the selection: from here to there, either way round */
    int top, left;                      /* the first row and column after the frozen ones */
};
struct view *view_of(ShSheet *s);
void views_forget(void);                /* another book */
struct view *cur(void);                 /* of the sheet shown */
ShRange selection(void);                /* with merged cells whole */
ShRange selection_used(void);           /* no further than there is anything */
void select_range(ShRange r, int show);
void go_to_cell(int row, int col, int extend);
void show_cell(int row, int col);
void cells_changed(void);               /* something was changed: draw again */
void show_sheet(ShSheet *s);
int  chart_selected(void);              /* -1: none */
void select_chart(int i);
void grid_init(MgfWidget *parent);
const struct geom *grid_geom(void);
/* A cell's rectangle in the grid; 0: out of sight. */
int  cell_rect(int row, int col, MgfRect *out);
void ants(const ShRange *r, ShSheet *s);        /* the dashed frame around what was copied; NULL: none */

/* ---- edit.c -------------------------------------------------------------------------------- */

int  editing(void);
ShSheet *edit_sheet(void);
void edit_start(const char *text, int inside);  /* text NULL: the cell's; inside: arrows move in the text */
int  edit_commit(void);                 /* 0, or -1: what was typed is wrong, and stays */
void edit_cancel(void);
int  edit_key(const MgfEvent *ev);      /* 1: used */
int  edit_wants_cell(void);             /* a formula, where a reference can be put */
void edit_reference(ShSheet *s, ShRange r);     /* put it, or in place of the last one */
void edit_insert(const char *text);
void edit_paint(L2dCanvas *c, int W, int H);    /* over the grid */
int  edit_press(int x, int y, int kind);        /* the mouse on the editor in the grid; kind as MGF_EV_*. 1: used */
void bar_init(MgfWidget *parent);
/* The references in the formula being written, for their frames. */
int  edit_ref(int i, ShSheet **s, ShRange *r, uint32_t *color);

/* ---- filter.c --------------------------------------------------------------------------------- */

struct want { ShSheet *s; int col; char **no; int n; char part[100]; };       /* texts not wanted; what must be in it */
struct want *want_of(ShSheet *s, int col, int make);
ShRange selection_block(void);
void filter_toggle(void);
void filter_menu(int col);              /* the button on its header */
void filter_forget(ShSheet *s);         /* the conditions; NULL: of all */
int  filter_on(ShSheet *s, int col);    /* a column hides something */
void filter_apply(void);                /* hide and show the rows again */
void filter_columns(ShSheet *s, int at, int n);         /* n columns came in at `at`, or -n went */
/* What the filter hides is not touched: the parts of r that are seen, one
   after the other (*at: r.r0 to start). 0: no more. */
int  shown_part(ShSheet *s, ShRange r, int *at, ShRange *out);
int  hides_some(ShSheet *s, ShRange r);
int  sort_block(ShRange *r);            /* what to sort; -1: nothing, or not so */
int  block_header(ShRange r);           /* is its first row a header? */
void sort_rows(ShRange r, const int *cols, const int *down, int n, int header);

/* ---- dialogs.c ---------------------------------------------------------------------------------- */

void dlg_format(int page);
void dlg_sort(void);
void dlg_page(void);
void dlg_chart(int i);                  /* -1: a new one, of the selection */
void dlg_function(void);
void dlg_names(void);
void put_borders(ShRange r, int kind, int line, long color);    /* kind: 1 none, 2 every cell, 3 around, 4 below... */
int  font_names(const char ***out);     /* families, sorted */
void chart_series(ShChart *c, ShRange r, int in_rows, int names, int labels);
void chart_guess(ShRange r, int type, int *names, int *labels, int *in_rows);
int  ask_save(void);                    /* 1 save, 0 do not, -1 stay */
int  ask_table(void);                   /* 1 sort whole rows, 0 only what is selected, -1 neither */

/* ---- sheet.c ------------------------------------------------------------------------------------- */

void say(const char *fmt, ...) __attribute__((format(printf, 1, 2)));   /* in the status bar */
void complain(const char *fmt, ...) __attribute__((format(printf, 1, 2)));      /* in a box */
const char *reason(const char *why);   /* one of libsheet's, translated */
void state_changed(void);               /* the selection or a cell: name box, bar, status */
void tabs_changed(void);
void restyle(void (*fn)(void *data, ShStyle *st), void *data);          /* the selection */
void restyle_shown(ShRange r, void (*fn)(void *data, ShStyle *st), void *data);         /* without what the filter hides */
int  too_many(ShRange r);               /* 1, and says so: more cells than there is memory for */
void fill_to(ShRange from, ShRange to);         /* the handle was dragged */
int  in_the_way(ShSheet *s, ShRange r);         /* 1, and says so: rows the filter hides, which cannot be moved */
void copied_moved(void);                /* rows or cells moved: what was cut is no longer where it was */
extern int quiet;                       /* --test: no boxes */
void wrap_on(void *data, ShStyle *st);
void act(int what);                     /* A_* */
enum {
    A_COPY = 1, A_CUT, A_PASTE, A_PASTE_VALUES, A_DELETE, A_UNDO, A_REDO, A_ALL, A_FILL_DOWN, A_FILL_RIGHT, A_SUM,
    A_ZOOM_IN, A_ZOOM_OUT, A_ZOOM_1, A_BOLD, A_ITALIC, A_UNDERLINE, A_INSERT_ROWS, A_INSERT_COLS, A_DELETE_ROWS, A_DELETE_COLS,
    A_HIDE_ROWS, A_SHOW_ROWS, A_HIDE_COLS, A_SHOW_COLS, A_FIT_ROWS, A_FIT_COLS, A_NEXT_SHEET, A_PREV_SHEET, A_FORMAT, A_MERGE,
    A_TODAY, A_NOW, A_ROW_HEIGHT, A_COL_WIDTH,
    A_NEW, A_OPEN, A_SAVE, A_SAVE_AS, A_PDF, A_PDF_SHEET, A_PRINT, A_PAGE, A_QUIT, A_FIND, A_FIND_NEXT, A_FIND_BACK, A_GO, A_PASTE_FORMATS,
    A_CLEAR_FORMATS, A_CLEAR_ALL, A_FUNCTION, A_NAMES, A_SORT, A_SORT_UP, A_SORT_DOWN, A_FILTER, A_CHART, A_CHART_EDIT, A_FREEZE, A_GRIDLINES,
    A_SHEET_ADD, A_SHEET_REMOVE, A_SHEET_RENAME, A_SHEET_LEFT, A_SHEET_RIGHT, A_SHEET_HIDE, A_SHEET_SHOW,
    A_PERCENT, A_THOUSANDS, A_CURRENCY, A_PLAIN, A_MORE_DIGITS, A_LESS_DIGITS, A_LEFT, A_CENTER, A_RIGHT, A_WRAP, A_COLOR, A_FILL,
    A_BORDER_NONE, A_BORDER_ALL, A_BORDER_AROUND, A_BORDER_BELOW
};

#endif
