/*
 * files.c - opening and saving by what kind of file it is.
 */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#include "keepfile.h"
#include "officefile.h"
#include "sheet_in.h"

ShBook *sh_open(const char *path, const char *lang, char *why, size_t n)
{
    unsigned char head[8] = { 0 };
    FILE *f = fopen(path, "rb");
    if (n)
        *why = '\0';
    if (!f) {
        snprintf(why, n, "%s", errno == ENOENT ? "no such file" : errno == EACCES ? "you may not read it" : "it cannot be read");
        return NULL;
    }
    size_t got = fread(head, 1, sizeof head, f);
    fclose(f);
    if (got >= 4 && !memcmp(head, "\xD0\xCF\x11\xE0", 4)) {
        snprintf(why, n, "an old Excel file (.xls) or one with a password: save it as .xlsx or .ods");
        return NULL;
    }
    if (got < 4 || memcmp(head, "PK\3\4", 4))
        return sh_read_csv(path, lang, 0, 1, why, n);

    size_t size = 0;
    OfZip *z = of_zip_open(path);
    uint8_t *kind = z ? of_zip_read(z, "mimetype", &size) : NULL;
    int ods = kind && strstr((char *)kind, "opendocument.spreadsheet") != NULL, other = kind && !ods;
    free(kind);
    of_zip_close(z);
    ShBook *b = !z || other ? NULL : sh_new();
    if (!b) {
        snprintf(why, n, "%s", !z ? "the file is damaged" : other ? "not a spreadsheet" : "out of memory");
        return NULL;
    }
    sh_set_locale(b, lang ? lang : "en");
    sh_hold(b, 1);
    sh_begin(b);
    int bad = ods ? ods_read(b, path, why, n) : xlsx_read(b, path, why, n);
    b->all = 1;
    sh_end(b);
    sh_forget(b);
    if (bad) {
        if (n && !*why)
            snprintf(why, n, "the file is damaged");
        sh_free(b);
        return NULL;
    }
    sh_hold(b, 0);
    return b;
}

int sh_save(ShBook *b, const char *path, char *why, size_t n)
{
    const char *dot = strrchr(path, '.');
    char real[PATH_MAX], part[PATH_MAX];
    int xlsx = dot && !strcasecmp(dot, ".xlsx"), ods = dot && !strcasecmp(dot, ".ods");
    if (n)
        *why = '\0';
    if (!xlsx && !ods && !(dot && (!strcasecmp(dot, ".csv") || !strcasecmp(dot, ".tsv") || !strcasecmp(dot, ".txt")))) {
        snprintf(why, n, "unknown kind of file: use .xlsx, .ods or .csv");
        return -1;
    }
    int r = keep_begin(path, real, part);
    if (r == 0) {
        errno = 0;
        r = xlsx ? xlsx_write(b, part) : ods ? ods_write(b, part) : csv_write(b->sheet[0], part, strcasecmp(dot, ".csv") ? '\t' : 0);
        if (r != 0) {
            int err = errno;
            unlink(part);
            errno = err;
        } else {
            r = keep_end(part, real);
        }
    }
    if (r != 0 && n)
        snprintf(why, n, "%s", errno == EACCES || errno == EPERM || errno == EROFS ? "you may not write there" : errno == ENOSPC ? "the disk is full" : "it cannot be written");
    return r;
}
