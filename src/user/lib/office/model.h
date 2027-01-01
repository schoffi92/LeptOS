/*
 * model.h - a text document in memory: what the readers (docx.c, odt.c)
 * make and the layout (pages.c) sets into pages. liboffice's own.
 *
 * Styles are resolved by the readers: every paragraph and piece of text
 * carries all its properties. Lengths are points. All of it is allocated
 * from the document (doc_new) and freed with it.
 */
#pragma once

#include "doc.h"
#include "officefile.h"

#define OF_PRIVATE __attribute__((visibility("hidden")))

/* ---- Properties. The readers go from the document's defaults through the
   styles to what a place itself says, each changing what it gives. */

enum { CAPS_ALL = 1, CAPS_SMALL };
struct cprops {
    const char *family, *lang;
    double size, spacing, rise;         /* rise: with vert, of the size */
    int bold, italic, underline, strike, caps, hidden, hyphenate;
    int vert;                           /* 1: raised or lowered by rise, and smaller */
    uint32_t color, background;         /* 0xAARRGGBB; background 0: none */
};

struct border { double width; uint32_t color; int style; };     /* width 0: none */
enum { LINE_SINGLE, LINE_DOUBLE, LINE_DASHED, LINE_DOTTED };
enum { TOP, RIGHT, BOTTOM, LEFT };

#define TABS 24
struct pprops {
    int align;                          /* TL_LEFT... */
    double left, right, first, before, after;
    double line_factor, line_height;
    int line_exact;
    TlTab tabs[TABS];                   /* from the text's edge, not the indent */
    int ntabs;
    int keep_next, keep_lines, widow, page_break;
    uint32_t background;
    struct border border[4];
    double border_gap;
    int outline;                        /* 0: text, 1..9: a heading */
    int list, level;                    /* the reader's list number, 0: none */
    int contextual;                     /* no space to a neighbour of the same style */
};

/* ---- The document -------------------------------------------------------------- */

enum { PLACE_INLINE, PLACE_LEFT, PLACE_RIGHT, PLACE_BLOCK, PLACE_FREE };
struct picture {
    const char *file;                   /* in the archive; NULL: nothing to show, a grey box */
    double w, h;
    int place;                          /* LEFT, RIGHT: text runs beside it; BLOCK: above and below; FREE: under or over it */
    double x, y;                        /* not inline: where; NAN: by place and paragraph */
    int x_page, y_page;                 /* counted from: 0 the text's left edge / the paragraph, 1 the page, 2 the margin;
                                           also | 4 in the middle, | 8 at the right or bottom */
    double gap;
    int behind;
    double crop[4];                     /* parts of it cut off: TOP, RIGHT, BOTTOM, LEFT */
    L2dSurface *pixels;
    int tried;
    struct picture *next_open;          /* of those with pixels */
};

struct block;
struct note { struct block *blocks; const char *label; };

enum { R_TEXT, R_IMAGE, R_NOTE, R_PAGE, R_PAGES, R_ANCHOR, R_BREAK };
struct run {
    int kind;                           /* BREAK: a new page */
    struct cprops c;
    const char *text;                   /* TEXT; ANCHOR: its name */
    const char *link;
    struct picture *picture;
    struct note *note;
    struct run *next;
};

struct para {
    struct pprops p;
    struct cprops c;                    /* of an empty line */
    const char *style;                  /* its name, for `contextual` */
    const char *label;                  /* a list's number or bullet; NULL: none */
    struct cprops label_c;
    int label_tab;                      /* a tab after it, not a space */
    int drop;                           /* a large letter the next paragraph goes around */
    struct run *runs, *last;
};

struct cell {
    struct block *blocks;
    int col, span, rows;                /* rows: how many it covers */
    uint32_t background;
    struct border border[4];
    double pad[4];
    int valign;                         /* 0 top, 1 middle, 2 bottom */
    struct cell *next;
};
struct row { struct cell *cells; double height; int exact, header, together; struct row *next; };
struct table {
    double *width;                      /* the columns' */
    int ncols;
    double indent;
    int align;
    double before, after;
    int page_break;
    int fits;                           /* a column grows for a long word */
    int place;                          /* PLACE_LEFT, RIGHT: text runs beside it, gap away */
    double y, gap;
    struct row *rows;
};

struct section {
    double w, h, top, bottom, left, right;
    double header_at, footer_at;        /* from the paper's edge */
    struct block *head[3], *foot[3];    /* DEFAULT, FIRST, EVEN */
    int first_page, even_pages;         /* those are used */
    int number;                         /* the first page's; 0: goes on */
    const char *number_format;
    int same_page;                      /* it does not begin a new page */
    struct section *after;              /* its second page is that one's first; NULL: goes on */
};
enum { DEFAULT, FIRST, EVEN };

enum { B_PARA, B_TABLE };
struct block {
    int kind;
    struct para *para;
    struct table *table;
    struct section *section;            /* of the body's blocks */
    struct block *next;
};
struct blocks { struct block *first, *last; };

/* A thing on a page, or in a strip (a cell's contents, a header, a note)
   that is still to be put on one. */
enum { PIECE_TEXT, PIECE_PICTURE, PIECE_AREA, PIECE_LINE };
enum { LAYER_BEHIND, LAYER_AREA, LAYER_LINE, LAYER_TEXT, LAYER_FRONT, LAYERS };
struct piece {
    int kind, layer;
    double x, y, w, h;                  /* LINE: to x + w, y + h */
    TlText *t;
    int first, last;                    /* its lines */
    long offset;                        /* of the text's start in doc_text; -1: not in it */
    struct picture *picture;
    const char *link;
    struct border line;
    uint32_t color;
    struct piece *next;
};
struct strip {
    struct piece *first, *last;
    double h;
    struct strip *notes, *next;         /* the footnotes called in it, for the page it comes on; the next of those */
};
struct page { struct section *section; int number, first; struct strip s; };
struct mem { struct mem *next; };
struct anchor { const char *name; size_t offset; };
struct heading { int level; size_t offset; const char *title; };

struct OfDoc {
    OfZip *zip;
    struct mem *mem;
    int failed;                         /* memory ran out, or: */
    int too_large;                      /* it would be more than MODEL_MAX */
    int reading;
    size_t used;                        /* while reading: what it has of memory */
    char *spare;                        /* for when there is no more: the readers go on to their next look at failed */
    size_t nspare;
    struct blocks body;
    const char *title, *author, *subject, *lang, *format;
    double tab_every;
    /* what the layout makes */
    TlFonts *fonts;
    struct page *pages;
    int npages, cappages;
    TlText **texts;                     /* to be freed */
    int ntexts, captexts;
    char *text;
    size_t ntext, captext;
    struct anchor *anchors;
    struct heading *headings;
    int nanchors, capanchors, nheadings, capheadings;
    struct picture *open;               /* the pictures in memory */
    size_t pixels;                      /* how many they have */
    /* of HTML */
    DocFetch fetch;
    void *fetch_data;
    int remote;                         /* pictures on the net, not shown */
    uint32_t paper;                     /* 0: white */
};

OF_PRIVATE void *doc_new(OfDoc *d, size_t n);           /* zeroed; never NULL: of the spare memory, and d->failed */
OF_PRIVATE char *doc_str(OfDoc *d, const char *s);      /* NULL stays NULL */
OF_PRIVATE char *doc_strn(OfDoc *d, const char *s, size_t n);
OF_PRIVATE int   doc_room(OfDoc *d, void **v, int n, int *cap, size_t size);

OF_PRIVATE struct para  *doc_add_para(OfDoc *d, struct blocks *to);
OF_PRIVATE struct table *doc_add_table(OfDoc *d, struct blocks *to);
OF_PRIVATE struct run   *doc_add_run(OfDoc *d, struct para *p, int kind, const struct cprops *c);
OF_PRIVATE void doc_add_text(OfDoc *d, struct para *p, const struct cprops *c, const char *link, const char *s);

/* A length or size from a file, kept to what a page can be: a damaged one
   may say anything. */
OF_PRIVATE double doc_sane(double v);
OF_PRIVATE void doc_sane_pads(double pad[4]);           /* a cell's margins */
OF_PRIVATE double doc_font_size(double v, double otherwise);

/* n as a list or page number: "decimal", "lowerRoman", "upperRoman",
   "lowerLetter", "upperLetter", "decimalZero", "none". */
OF_PRIVATE void doc_number(int n, const char *format, char *out, size_t size);
/* A character of the fonts Symbol and Wingdings, as Unicode has it. */
OF_PRIVATE uint32_t doc_symbol(uint32_t ch, const char *family);
OF_PRIVATE int doc_encode(uint32_t ch, char *out);      /* UTF-8, ended; its length */

OF_PRIVATE L2dSurface *doc_decode(const void *data, size_t n);

OF_PRIVATE int docx_read(OfDoc *d, char *why, size_t n);        /* 0, or -1 */
OF_PRIVATE int odt_read(OfDoc *d, char *why, size_t n);
