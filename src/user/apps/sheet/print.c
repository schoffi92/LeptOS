/*
 * print.c - sheets on paper: divided into pages, for a printer or a PDF.
 */
#include <math.h>
#include <time.h>

#include "app.h"
#include "pdfout.h"

struct job {
    PrintJob *out;
    const char *title;
    int page, pages;                    /* out NULL: only counting */
};

/* A header or footer: "&L", "&C", "&R" say where, "&P" and so on what. */
static void margin_text(L2dCanvas *c, const struct job *j, ShSheet *s, const char *code, double left, double right, double y)
{
    char part[3][400] = { "", "", "" }, t[300];
    int at = 1;
    time_t now = time(NULL);
    struct tm *tm = localtime(&now);
    for (; *code; code++) {
        *t = '\0';
        if (*code != '&' || !code[1]) {
            snprintf(t, sizeof t, "%c", *code);
        } else {
            switch (*++code) {
            case 'L': case 'l': at = 0; break;
            case 'C': case 'c': at = 1; break;
            case 'R': case 'r': at = 2; break;
            case 'P': case 'p': snprintf(t, sizeof t, "%d", j->page); break;
            case 'N': case 'n': snprintf(t, sizeof t, "%d", j->pages); break;
            case 'D': case 'd': if (tm) strftime(t, sizeof t, "%Y-%m-%d", tm); break;
            case 'T': case 't': if (tm) strftime(t, sizeof t, "%H:%M", tm); break;
            case 'F': case 'f': snprintf(t, sizeof t, "%s", j->title); break;
            case 'A': case 'a': snprintf(t, sizeof t, "%s", sh_sheet_name(s)); break;
            case '&': strcpy(t, "&"); break;
            case '"':                   /* a font: "&"Arial,Bold"" */
                while (code[1] && *++code != '"')
                    ;
                break;
            default:                    /* a size, or something not known */
                while (code[1] >= '0' && code[1] <= '9' && *code >= '0' && *code <= '9')
                    code++;
            }
        }
        size_t n = strlen(part[at]);
        snprintf(part[at] + n, sizeof part[at] - n, "%s", t);
    }
    ShStyle plain;
    double size;
    int fake;
    sh_style_init(&plain);
    L2dFont *f = cell_font(&plain, &size, &fake);
    draw_line(c, f, fake, 9, left, y, -1, part[0], 0xFF000000);
    draw_line(c, f, fake, 9, (left + right) / 2, y, 0, part[1], 0xFF000000);
    draw_line(c, f, fake, 9, right, y, 1, part[2], 0xFF000000);
}

/* Where pages begin: out[0] = 0, ... Returns how many pages. */
static int divide(const struct geom *g, int rows, int n, double room, int **out)
{
    int *at = malloc(sizeof *at), pages = 0, cap = 1;
    for (int i = 0; at && i < n;) {
        double from = rows ? geom_y(g, i) : geom_x(g, i);
        if (pages + 1 >= cap) {
            int *more = realloc(at, (size_t)(cap *= 2) * sizeof *at);
            if (!more)
                break;
            at = more;
        }
        at[pages++] = i;
        int k = i + 1;
        while (k < n && (rows ? geom_y(g, k + 1) : geom_x(g, k + 1)) - from <= room + 0.01)
            k++;
        i = k;
    }
    if (at)
        at[pages] = n;
    *out = at;
    return pages;
}

static int put_sheet(struct job *j, ShSheet *s)
{
    ShPage p;
    int rows, cols;
    sh_page(s, &p);
    sh_used(s, &rows, &cols);
    /* Looks without content, and charts, are printed too. */
    int looks_r, looks_c;
    sh_extent(s, &looks_r, &looks_c);
    for (int i = rows; i < looks_r && i < rows + 2000; i++)
        for (int k = 0; k < imax(cols, looks_c) && k < 200; k++) {
            const ShStyle *st = sh_style(s, i, k);
            if (st->fill >= 0 || st->border[0].line || st->border[1].line || st->border[2].line || st->border[3].line) {
                rows = i + 1;
                if (k >= cols) cols = k + 1;
            }
        }
    struct geom g = { 0 };
    geom_make(&g, s, 1, 0);
    ShChart c;
    for (int i = 0; sh_chart(s, i, &c) == 0; i++) {
        rows = imax(rows, geom_row(&g, geom_y(&g, c.row) + c.dy + c.height) + 1);
        cols = imax(cols, geom_col(&g, geom_x(&g, c.col) + c.dx + c.width) + 1);
    }
    if (!rows || !cols) {
        geom_free(&g);
        return 0;
    }
    double W = p.landscape ? p.height : p.width, H = p.landscape ? p.width : p.height, head = p.headings ? 14 : 0, side = p.headings ? 30 : 0;
    double room_w = W - p.left - p.right, room_h = H - p.top - p.bottom, scale = p.scale > 0 ? p.scale : 1;
    if (room_w < 40 || room_h < 40)
        p.left = p.right = p.top = p.bottom = 20, room_w = W - 40, room_h = H - 40;
    int *across = NULL, *down = NULL, wide = 0, high = 0;
    if (p.fit_width || p.fit_height)
        scale = 1;
    for (;;) {                          /* smaller until it fits on so many pages */
        double w = room_w / scale - side, h = room_h / scale - head;
        double titles = p.title0 >= 0 ? geom_y(&g, p.title1 + 1) - geom_y(&g, p.title0) : 0;
        if (titles > h / 2) titles = 0;
        free(across);
        free(down);
        wide = divide(&g, 0, cols, w, &across);
        high = divide(&g, 1, rows, h - titles, &down);
        if (!across || !down || scale <= 0.1 || ((!p.fit_width || wide <= p.fit_width) && (!p.fit_height || high <= p.fit_height)) || (!p.fit_width && !p.fit_height))
            break;
        scale *= 0.97;
    }
    int bad = !across || !down;
    for (int x = 0; !bad && x < wide; x++)
        for (int y = 0; y < high; y++) {
            ShRange r = { down[y], across[x], down[y + 1] - 1, across[x + 1] - 1 };
            j->page++;
            if (!j->out)
                continue;
            L2dCanvas *cv = print_page(j->out, W, H);
            if (!cv) {
                bad = 1;
                break;
            }
            double w = geom_x(&g, r.c1 + 1) - geom_x(&g, r.c0);
            l2d_save(cv);
            l2d_translate(cv, p.center ? p.left + (room_w - (w + side) * scale) / 2 : p.left, p.top);
            l2d_scale(cv, scale, scale);
            double at = head;
            int flags = p.gridlines ? DRAW_GRID : 0;
            if (p.title0 >= 0 && r.r0 > p.title0) {
                ShRange t = { p.title0, r.c0, imin(p.title1, r.r0 - 1), r.c1 };
                draw_cells(cv, &g, t, side, at, flags);
                at += geom_y(&g, t.r1 + 1) - geom_y(&g, t.r0);
            }
            draw_cells(cv, &g, r, side, at, flags);
            l2d_save(cv);
            l2d_clip_rect(cv, side, at, w, geom_y(&g, r.r1 + 1) - geom_y(&g, r.r0));
            for (int i = 0; sh_chart(s, i, &c) == 0; i++)
                draw_chart(cv, s, &c, side + geom_x(&g, c.col) + c.dx - geom_x(&g, r.c0), at + geom_y(&g, c.row) + c.dy - geom_y(&g, r.r0), 1);
            l2d_restore(cv);
            if (p.headings) {
                char name[24];
                for (int i = r.c0; i <= r.c1; i++) {
                    sh_cell_name(-1, i, 0, name);
                    draw_line(cv, ui_font(0), 0, 7.5, side + (geom_x(&g, i) + geom_x(&g, i + 1)) / 2 - geom_x(&g, r.c0), 10, 0, name, 0xFF606060);
                }
                for (int i = r.r0; i <= r.r1; i++) {
                    snprintf(name, sizeof name, "%d", i + 1);
                    if (geom_y(&g, i + 1) > geom_y(&g, i))
                        draw_line(cv, ui_font(0), 0, 7.5, side - 4, at + geom_y(&g, i + 1) - geom_y(&g, r.r0) - 3, 1, name, 0xFF606060);
                }
            }
            l2d_restore(cv);
            if (*p.header) margin_text(cv, j, s, p.header, p.left, W - p.right, p.top / 2 + 4);
            if (*p.footer) margin_text(cv, j, s, p.footer, p.left, W - p.right, H - p.bottom / 2 + 4);
            if (!x && !y && print_pdf(j->out))
                pdf_outline(print_pdf(j->out), 0, sh_sheet_name(s), j->page, 0);
        }
    free(across);
    free(down);
    geom_free(&g);
    return bad ? -1 : 0;
}

static int put_all(struct job *j, ShBook *b, ShSheet *only)
{
    int bad = 0;
    j->page = 0;
    for (int i = 0; i < sh_sheets(b) && !bad; i++) {
        ShSheet *s = sh_sheet(b, i);
        if (only ? s == only : !sh_hidden(s))
            bad = put_sheet(j, s) != 0;
    }
    return bad ? -1 : j->page;
}

int count_pages(ShBook *b, ShSheet *only)
{
    struct job j = { .title = "" };
    return put_all(&j, b, only);
}

int draw_sheets(PrintJob *out, ShBook *b, ShSheet *only, const char *title)
{
    struct job j = { .title = title, .pages = count_pages(b, only) };    /* first: "page 1 of 9" */
    j.out = out;
    return j.pages > 0 ? put_all(&j, b, only) : j.pages;
}

int export_pdf(ShBook *b, ShSheet *only, const char *file, const char *title)
{
    int n = count_pages(b, only);
    if (n <= 0)
        return n;
    PrintJob *out = print_begin(NULL, NULL, title, file);
    if (!out)
        return -1;
    PdfInfo info = { .title = title, .creator = "LeptOS " APP, .created = time(NULL) };
    pdf_info(print_pdf(out), &info);
    if (draw_sheets(out, b, only, title) < 0) {
        print_cancel(out);
        return -1;
    }
    return print_end(out) == 0 ? n : -1;
}
