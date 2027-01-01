/*
 * pdf_internal.h - libpdfout's own (pdfout.h is its interface).
 *
 *   file.c     the file: objects, streams, pages, contents list
 *   page.c     a page: liblept2d's device, drawing as PDF operators
 *   pdffont.c  fonts: the letters used, cut out of the font file
 */
#pragma once

#include <stdarg.h>
#include <stdio.h>

#include "pdfout.h"

#define PDF_PRIVATE __attribute__((visibility("hidden")))

struct buf { char *p; size_t n, cap; int failed; };
PDF_PRIVATE void buf_add(struct buf *b, const void *p, size_t n);
PDF_PRIVATE void buf_f(struct buf *b, const char *how, ...) __attribute__((format(printf, 2, 3)));
PDF_PRIVATE void buf_num(struct buf *b, double v);      /* a number and a space */
PDF_PRIVATE void buf_text(struct buf *b, const char *utf8);     /* as a PDF text string */
PDF_PRIVATE void buf_hex(struct buf *b, const char *s);   /* its bytes as <...> */
PDF_PRIVATE void buf_free(struct buf *b);

struct pdf_font {
    L2dFont *font;
    int object;                         /* the number of its font object */
    int glyphs;                         /* how many it has */
    uint32_t *ch;                       /* for each glyph used: its character + 1, 1: none known; 0: not used */
    int kind;                           /* PDF_TRUETYPE, PDF_CFF; 0: cannot go along, drawn as areas */
};
enum { PDF_TRUETYPE = 1, PDF_CFF };

struct pdf_image { uint32_t hash; int width, height, object; };
struct pdf_state { double alpha; int blend, object; };
struct pdf_shade { int object; };
struct pdf_anchor { char *name; int page; double y; };
struct pdf_entry { int level, page; double y; char *title; };

struct PdfOut {
    FILE *f;
    char *path;
    long *at;                           /* where object i+1 begins; 0: not written */
    int nobjects, capobjects, failed;
    int catalog, pages, info;           /* objects */
    int *page;                          /* the pages' */
    double *page_height;
    int npages, cappages;
    char *lang;
    struct pdf_font *fonts;
    struct pdf_image *images;
    struct pdf_state *states;
    int nfonts, capfonts, nimages, capimages, nstates, capstates;
    struct pdf_entry *entries;
    int nentries, capentries;
    struct pdf_anchor *anchors;
    int nanchors, capanchors;
    struct page *now;                   /* the page being drawn */
    L2dCanvas *canvas;
};

PDF_PRIVATE int  pdf_room(PdfOut *o, void **v, int n, int *cap, size_t size);  /* one more; 0 or -1 */
PDF_PRIVATE int  pdf_object(PdfOut *o);                 /* a new number */
PDF_PRIVATE void pdf_begin(PdfOut *o, int object);      /* "n 0 obj"; then write to o->f */
PDF_PRIVATE void pdf_end(PdfOut *o);
/* A whole object. dict: its entries, without << >> and the length. */
PDF_PRIVATE void pdf_stream(PdfOut *o, int object, const char *dict, const void *data, size_t n, int compress);

PDF_PRIVATE void pdf_page_end(PdfOut *o);               /* write o->now, free the canvas */
PDF_PRIVATE struct pdf_font *pdf_font_of(PdfOut *o, L2dFont *f);        /* NULL: no memory */
PDF_PRIVATE void pdf_fonts_write(PdfOut *o);
