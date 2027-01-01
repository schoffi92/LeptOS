/*
 * sheet_in.h - libsheet's insides.
 *
 *   text.c     numbers, dates and formats: read and shown
 *   expr.c     formulas: read, written in three dialects, shifted
 *   book.c     sheets, cells, styles, the journal (undo)
 *   calc.c     what depends on what; recalculation
 *   eval.c     evaluation: values, operators, calls
 *   funcs.c, funcs2.c   the functions
 *   edit.c     copy, paste, move, fill, sort, find, rows and columns
 *   props.c    a sheet's paper, filter and charts; the book's font
 *   csv.c      CSV files
 *   xlsx.c, ods.c, files.c   XLSX and ODS files; which it is
 */
#ifndef SHEET_IN_H
#define SHEET_IN_H

#include "sheet.h"

#define SH_PRIVATE __attribute__((visibility("hidden")))

struct cell;

/* ---- The language ---------------------------------------------------------- */

struct lang {
    char name[3];
    char decimal;                       /* '.' or ',' */
    const char *group;                  /* between thousands, UTF-8 */
    char arg, arrcol, arrrow;           /* between arguments; in {1,2;3,4} */
    char order[4];                      /* "mdy" */
    char datesep;
    const char *date;                   /* the format a typed date gets */
    const char *currency;               /* and an amount */
    const char *months[12], *mon[12], *days[7], *day[7];    /* days from Sunday */
};
SH_PRIVATE const struct lang *sh_lang(const char *name);

/* ---- Formulas (expr.c) ------------------------------------------------------- */

enum op {
    X_NUM, X_STR, X_BOOL, X_ERR, X_REF, X_NAME, X_FUNC, X_ARRAY, X_MISSING, X_RAW,
    X_PAREN, X_NEG, X_PLUS, X_PERCENT,
    X_ADD, X_SUB, X_MUL, X_DIV, X_POW, X_CAT, X_EQ, X_NE, X_LT, X_LE, X_GT, X_GE, X_RANGE
};

enum { R_ABS_R0 = 1, R_ABS_C0 = 2, R_ABS_R1 = 4, R_ABS_C1 = 8, R_AREA = 16, R_ROWS = 32, R_COLS = 64, R_BAD = 128 };

struct ref {                            /* a cell or a range */
    ShSheet *sheet;                     /* NULL: the formula's own */
    int r0, c0, r1, c1;
    unsigned flags;                     /* R_ROWS: "3:4", R_COLS: "A:B" */
};

struct func;
struct node {
    uint8_t op;
    int n;                              /* X_ARRAY: columns; else kids */
    struct node **kid;                  /* X_ARRAY: the elements, row by row */
    int rows;                           /* X_ARRAY */
    double num;                         /* X_NUM, X_BOOL; X_ERR: which */
    const char *str;                    /* X_STR, X_NAME, X_RAW; X_FUNC: as written */
    struct ref ref;
    const struct func *fn;              /* X_FUNC; NULL: unknown */
};

struct chunk;
struct pool { struct chunk *first; };   /* memory freed all at once */
SH_PRIVATE void *pool_get(struct pool *p, size_t n);
SH_PRIVATE char *pool_str(struct pool *p, const char *s, size_t n);
SH_PRIVATE void  pool_free(struct pool *p);
SH_PRIVATE void  pool_reset(struct pool *p);        /* keeps some for the next time */

struct expr {
    struct pool pool;
    struct node *root;
    int isvolatile, unknown;            /* NOW()...; a function or text we do not know */
    int subtotal;                       /* SUBTOTAL is in it: other SUBTOTALs pass it over */
    ShValue last;                       /* of an unknown one: what it was when the file was saved (text in pool) */
    int named;                          /* it uses names */
    int array;                          /* {=...}: arrays all through, their first value shown */
};

enum dialect { D_USER, D_XLSX, D_ODF };

/* The text after '='. row, col: where the formula is (for ODF's relative
   names nothing; kept for errors). NULL: why. */
SH_PRIVATE struct expr *expr_parse(ShBook *b, const char *text, enum dialect d, char *why, size_t n);
SH_PRIVATE struct expr *expr_raw(const char *text);     /* text kept as it is */
SH_PRIVATE struct expr *expr_copy(const struct expr *e);
SH_PRIVATE void expr_free(struct expr *e);
SH_PRIVATE void expr_each_ref(struct node *n, void (*fn)(void *data, struct ref *r), void *data);
/* Moved by rows, cols, like a copy: the relative parts shift. */
SH_PRIVATE void expr_shift(struct expr *e, int rows, int cols);
/* n rows (cols: columns) inserted at `at` in sheet, or -n deleted; own: the
   formula's sheet. 0: nothing changed, 1: changed, 2: something is lost. */
SH_PRIVATE int  expr_adjust(struct expr *e, ShSheet *own, ShSheet *sheet, int cols, int at, int n);

struct out { char *p; size_t n, cap; int failed; };     /* text being made */
SH_PRIVATE void out_bytes(struct out *o, const char *s, size_t n);
SH_PRIVATE void out_str(struct out *o, const char *s);
SH_PRIVATE void out_char(struct out *o, char c);
SH_PRIVATE void out_num(struct out *o, double v, char decimal);
SH_PRIVATE void expr_print(struct out *o, const ShBook *b, const struct expr *e, enum dialect d);
SH_PRIVATE void ref_print(struct out *o, const struct ref *r, enum dialect d);
/* One reference at s, alone; its length, or 0. */
SH_PRIVATE size_t ref_parse(ShBook *b, const char *s, enum dialect d, struct ref *r);

/* ---- Cells (book.c) ------------------------------------------------------------ */

enum { K_FORMULA = 10 };                /* besides SH_EMPTY... */

struct content {
    uint8_t kind;
    uint8_t error;
    double number;
    char *text;
    struct expr *expr;
};

struct need { struct area *area; int at; };             /* its place in area->who */

struct cell {
    struct content k;
    ShValue value;                      /* a formula's result; its text is vtext */
    char *vtext;
    ShSheet *sheet;
    int row, col, style;
    struct need *needs;
    int nneeds;
    uint8_t dirty, busy, bound, isvolatile;
};

struct row { int n, cap; struct cell **cell; float height; int style; };        /* cells by column */
struct colprop { float width; int style; };

struct named { char *name; ShSheet *sheet; struct expr *expr; };

struct tile;
struct ShSheet {
    ShBook *book;
    char *name;
    int gone;                           /* removed (kept: undo, formulas) */
    struct row **row;
    int nrow, caprow;
    struct colprop *col;
    int ncol;
    ShRange *merge;
    int nmerge;
    int frows, fcols;
    /* calc.c: who listens to which cells */
    struct tile **tile;                 /* a hash table */
    struct area **wide;
    int nwide, capwide;
    struct props *p;
};

/* Of a sheet, besides its cells. Changed as a whole: a new one is put in
   the old one's place, which goes to the journal. */
struct chart { ShChart c; struct expr *e[SH_SERIES][3]; };      /* c's own ranges are empty: name, values, labels */
struct props {
    ShPage page;
    int filter, hidden, nogrid;
    ShRange fr;
    double width, height;               /* of columns, rows without their own */
    struct chart *chart;
    int nchart;
};
SH_PRIVATE struct props *props_new(void);
SH_PRIVATE struct props *props_copy(const struct props *p);
SH_PRIVATE void props_free(struct props *p);
SH_PRIVATE void put_props(ShSheet *s, struct props *p);         /* taken */
/* The charts' ranges changed by fn, in every sheet. fn: is it another one now? */
SH_PRIVATE void props_follow(ShBook *b, int (*fn)(void *data, struct expr *e, ShSheet *own), void *data);

struct record;
struct step { struct record *r; int n, cap; };

struct ShBook {
    ShSheet **sheet;
    int nsheet;
    ShSheet **gone;
    int ngone;
    struct named *name;
    int nname;
    const struct lang *lang;
    ShStyle *style;                     /* [0]: the plain one */
    int nstyle, capstyle;
    int *stylehash, nstylehash;
    char font[64];
    double size;
    unsigned lost;
    double epoch;                       /* 1462: dates count from 1904 */
    int hold, nest;
    unsigned long serial, id;           /* id: which book this is, of all there were */
    /* the journal */
    struct step *undo, *redo, now;
    int nundo, nredo, redoing;
    /* recalculation */
    struct { ShSheet *s; int r, c; } *changed;
    int nchanged, capchanged;
    int all;                            /* everything is to be recalculated */
    int stale;                          /* the areas are to be made again */
    struct cell **vol;
    int nvol, capvol;
    struct area **areahash;
    int nareahash, narea;
    unsigned pass;
    struct pool scratch;
};

SH_PRIVATE struct cell *cell_at(const ShSheet *s, int row, int col);    /* NULL: none */
SH_PRIVATE struct cell *cell_make(ShSheet *s, int row, int col);
SH_PRIVATE int  row_from(const struct row *r, int col);         /* the index of the first cell at or after col */
SH_PRIVATE void content_free(struct content *k);
SH_PRIVATE void content_copy(struct content *to, const struct content *from);
SH_PRIVATE void put_content(ShSheet *s, int row, int col, struct content k);    /* k is taken; journaled */
SH_PRIVATE void put_style(ShSheet *s, int row, int col, int style);
SH_PRIVATE int  style_id(ShBook *b, const ShStyle *st);
SH_PRIVATE int  style_of(const ShSheet *s, int row, int col);
SH_PRIVATE void put_rowprop(ShSheet *s, int row, float height, int style);
SH_PRIVATE void put_colprop(ShSheet *s, int col, float width, int style);
SH_PRIVATE void put_merges(ShSheet *s, const ShRange *m, int n);
SH_PRIVATE void put_names(ShBook *b, struct named *name, int n);        /* taken */
SH_PRIVATE void put_structure(ShSheet *s, int cols, int at, int n);     /* insert n, or delete -n: all empty by now */
SH_PRIVATE const struct named *find_name(const ShBook *b, const ShSheet *own, const char *name);
SH_PRIVATE void changed(ShBook *b);     /* at the end of every change: recalculates, unless held */
SH_PRIVATE void journal_free(ShBook *b);
/* For the files: a formula with the value it was saved with. */
SH_PRIVATE void put_formula(ShSheet *s, int row, int col, const char *text, enum dialect d, const ShValue *saved);
SH_PRIVATE void each_formula(ShBook *b, void (*fn)(void *data, struct cell *c), void *data);

/* ---- Recalculation (calc.c) ----------------------------------------------------- */

SH_PRIVATE void calc_bind(struct cell *c);              /* a formula has come */
SH_PRIVATE void calc_unbind(struct cell *c);            /* or goes */
SH_PRIVATE void calc_changed(ShSheet *s, int row, int col);
SH_PRIVATE void calc_stale(ShBook *b);                  /* cells moved, names changed */
SH_PRIVATE void calc_run(ShBook *b);
SH_PRIVATE void calc_free(ShBook *b);
SH_PRIVATE void set_result(struct cell *c, const ShValue *v);
SH_PRIVATE void expr_remember(struct expr *e, const ShValue *v);       /* e->last; NULL: nothing */

/* ---- Evaluation (eval.c) ---------------------------------------------------------- */

enum { V_EMPTY, V_NUM, V_STR, V_BOOL, V_ERR, V_REF, V_ARR, V_MISSING };
struct arr;
struct val { uint8_t t; union { double n; const char *s; int e; struct ref *r; struct arr *a; }; };
struct arr { int rows, cols; struct val v[]; };

struct calc {
    ShBook *b;
    ShSheet *sheet;
    int row, col;
    struct pool *pool;                  /* all values of one evaluation */
    struct cell *want;                  /* a cell that must be calculated before this one */
    int depth;
    int visible;                        /* SUBTOTAL's: 1 without rows the filter hides, 2 without hidden ones */
};

struct func {
    const char *name, *spec;            /* spec: a letter per argument: s one value, a anything;
                                           after '|' optional; '+' at the end: the last ones repeat
                                           ("2+": the last two); '*' first: called with its nodes */
    struct val (*fn)(struct calc *k, struct val *a, int n);
    struct val (*lazy)(struct calc *k, struct node **a, int n, int any);
    const char *args, *about;
    int flags;
};
enum { F_VOLATILE = 1, F_NEW = 2 };     /* F_NEW: "_xlfn." before it in XLSX */

SH_PRIVATE extern const struct func sh_funcs[], sh_funcs2[];
SH_PRIVATE const struct func *func_find(const char *name, size_t n);

SH_PRIVATE struct val eval(struct calc *k, const struct node *n, int any);     /* any: ranges and arrays may come out */
SH_PRIVATE struct val v_num(double n);
SH_PRIVATE struct val v_bool(int b);
SH_PRIVATE struct val v_err(int e);
SH_PRIVATE struct val v_str(struct calc *k, const char *s, size_t n);
SH_PRIVATE struct val v_text(const char *s);                    /* a string that stays */
SH_PRIVATE struct val v_arr(struct calc *k, int rows, int cols);
SH_PRIVATE struct val cell_val(struct calc *k, ShSheet *s, int row, int col);
SH_PRIVATE struct val scalar(struct calc *k, struct val v);     /* of a range: the one in this row or column */
SH_PRIVATE void dims(struct calc *k, const struct val *v, int *rows, int *cols);       /* whole columns: as far as used */
SH_PRIVATE struct val item(struct calc *k, const struct val *v, int row, int col);
/* Conversions; *err: the error, if any (left alone if none). */
SH_PRIVATE double to_num(struct calc *k, struct val v, int *err);
SH_PRIVATE const char *to_str(struct calc *k, struct val v, int *err);
SH_PRIVATE int    to_bool(struct calc *k, struct val v, int *err);
/* Every value in v that is not empty, row by row; stop: fn returned not 0. */
SH_PRIVATE int    each(struct calc *k, const struct val *v, int (*fn)(void *data, struct val x, int row, int col), void *data);
SH_PRIVATE int    compare(struct calc *k, struct val a, struct val b);  /* as '<' and '=' see them */
SH_PRIVATE int    text_cmp(const char *a, const char *b);               /* capitals or not */
/* "Wild*c?rds", with ~ before one that is meant: does all of s match? */
SH_PRIVATE int    wild(const char *pattern, const char *s);
struct crit { int op; int isnum, blank; double num; const char *text; int iswild; struct val v; };
SH_PRIVATE void   crit_read(struct calc *k, struct val v, struct crit *c);      /* ">=5", "a*" */
SH_PRIVATE int    crit_ok(struct calc *k, const struct crit *c, struct val v);

/* ---- Files ------------------------------------------------------------------------------ */

SH_PRIVATE int  xlsx_read(ShBook *b, const char *path, char *why, size_t n);
SH_PRIVATE int  xlsx_write(ShBook *b, const char *path);
SH_PRIVATE int  ods_read(ShBook *b, const char *path, char *why, size_t n);
SH_PRIVATE int  ods_write(ShBook *b, const char *path);
SH_PRIVATE int  csv_write(const ShSheet *s, const char *path, int separator);  /* straight into it */
/* What a format is made of, for ods.c. */
enum { FP_END, FP_TEXT, FP_DIGIT, FP_POINT, FP_COMMA, FP_PERCENT, FP_EXP, FP_SLASH, FP_AT, FP_DATE, FP_AMPM, FP_ELAPSED, FP_GENERAL, FP_CURRENCY, FP_BRACKET };
SH_PRIVATE const char *format_piece(const char *s, int *what, const char **from, size_t *len);  /* stops at ';' too */

/* ---- Text (text.c) ------------------------------------------------------------------- */

SH_PRIVATE size_t format_value(const ShBook *b, const ShValue *v, const char *format, char *out, size_t n, long *color);
SH_PRIVATE int    parse_number(const struct lang *l, double epoch, const char *s, double *v, char *format);
SH_PRIVATE void   num_text(double v, char *out, size_t n, char decimal);       /* as short as it goes */
SH_PRIVATE long   days_of(int y, int m, int d);                 /* m, d may be out of range */
SH_PRIVATE void   day_parts(long days, int *y, int *m, int *d);
SH_PRIVATE size_t utf8_get(const char *s, uint32_t *c);         /* bytes taken, 0 at the end */
SH_PRIVATE size_t utf8_put(char *s, uint32_t c);
SH_PRIVATE uint32_t fold(uint32_t c);                           /* a small letter */
SH_PRIVATE uint32_t upper(uint32_t c);

#endif
