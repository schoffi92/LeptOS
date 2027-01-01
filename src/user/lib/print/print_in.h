/* print_in.h - what the parts of libprint share. */
#ifndef PRINT_IN_H
#define PRINT_IN_H

#include <stdio.h>
#include <sys/types.h>

#include "libintl.h"
#include "print.h"

#define _(s) dgettext("libprint", s)
#define N_(s) (s)

/* ---- ipp.c: requests and answers (RFC 8010) ---- */

enum { IPP_PRINT_JOB = 2, IPP_CANCEL_JOB = 8, IPP_GET_JOB = 9, IPP_GET_PRINTER = 11 };
enum { IPP_OPERATION = 1, IPP_JOB = 2, IPP_END = 3, IPP_PRINTER = 4, IPP_UNSUPPORTED = 5 };
enum { IPP_INTEGER = 0x21, IPP_BOOLEAN = 0x22, IPP_ENUM = 0x23, IPP_RESOLUTION = 0x32, IPP_RANGE = 0x33,
       IPP_TEXT = 0x41, IPP_NAME = 0x42, IPP_KEYWORD = 0x44, IPP_URI = 0x45, IPP_CHARSET = 0x47, IPP_LANGUAGE = 0x48, IPP_MIME = 0x49 };

struct ippbuf { uint8_t *p; size_t n, cap; int bad; };
void prt_ipp_begin(struct ippbuf *b, int op, const char *uri);      /* with the attributes every request has */
void prt_ipp_group(struct ippbuf *b, int group);
void prt_ipp_str(struct ippbuf *b, int tag, const char *name, const char *value);   /* name NULL: one more value */
void prt_ipp_int(struct ippbuf *b, int tag, const char *name, int value);

struct ippval { int group, tag; const char *name; const uint8_t *p; int n; };
struct ippans { int status, n; struct ippval *v; uint8_t *raw; char *names; };
int  prt_ipp_parse(uint8_t *raw, size_t n, struct ippans *a);       /* takes raw; 0, -1 */
void prt_ipp_free(struct ippans *a);
/* The i-th value of an attribute; NULL. */
const struct ippval *prt_ipp_find(const struct ippans *a, const char *name, int i);
int  prt_ipp_number(const struct ippval *v, int other);
void prt_ipp_copy(const struct ippval *v, char *out, size_t n);     /* its text; "" */
int  prt_ipp_has(const struct ippans *a, const char *name, const char *value);

/* Send a request, and a file after it (NULL), and read the answer. stop: asked
   now and then; nonzero ends it. 0; -1: why; -2: nobody answers at that
   address; -3: stopped. */
extern int prt_patience;                /* how long a printer may take nothing of a document, in seconds */
int  prt_ipp_call(const char *uri, struct ippbuf *b, const char *file, int (*stop)(void *), void *data, struct ippans *a, char *why, size_t nwhy);
void prt_ipp_status(int status, char *out, size_t n);       /* in words */

/* ---- find.c ---- */
int  prt_find_at(const char *address, int port, PrintPrinter **out, int ms);
int  prt_find_question(uint8_t *out, size_t room);
int  prt_find_answer(const uint8_t *m, int n, uint32_t from, PrintPrinter **list, int count);     /* how many now */

/* ---- raster.c: PWG 5102.4 and Apple's URF ---- */
struct raster { FILE *f; int urf, w, h, dpi, gray, sides, back, pages, bad; uint8_t *line, *out; const char *media; double pw, ph; };
int  prt_raster_begin(struct raster *r, FILE *f, int urf, const char *media, int dpi, int gray, int sides, int back);
int  prt_raster_page(struct raster *r, const L2dSurface *s);
int  prt_raster_end(struct raster *r);              /* 0, -1; f stays open */

/* ---- job.c ---- */
int  prt_spool_dir(char *out, size_t n);            /* made; 0, -1 */
int  prt_read_line(const char *text, const char *key, char *out, size_t n); /* key=value; 1, 0 */
int  prt_write_text(const char *path, const char *text);    /* whole or not at all */
char *prt_read_text(const char *path);              /* free(); NULL */
struct jobfile { char id[32], title[200], printer[128], uri[400], service[128], format[40], sides[32], media[64]; int copies, gray, pages, can_copies; int64_t time; };
int  prt_job_read(const char *path, struct jobfile *j);
/* What printd does with a job: 0 done, -1 failed, -2 not reachable (later
   again), -3 cancelled. told: what happens is told as it does. */
/* print_begin; program: a PDF's maker, or NULL. */
PrintJob *prt_begin(const PrintPrinter *p, const PrintOptions *o, const char *title, const char *program, const char *path);
int  prt_job_send(const char *dir, const struct jobfile *j, void (*told)(void *, int state, const char *what), void *data);
#endif
