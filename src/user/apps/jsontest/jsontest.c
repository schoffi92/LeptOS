/*
 * jsontest - cJSON (third_party/cJSON, a static library) on LeptOS.
 *
 * Parses /sample.json from the drive, checks what came out (numbers,
 * Unicode escapes, arrays, objects, null), changes it, writes it to a file,
 * reads that back and compares. Then the error cases: broken JSON must be
 * refused, and nesting deeper than CJSON_NESTING_LIMIT must be refused
 * before it can use up the 16 KiB stack.
 */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "cJSON.h"

static int failures;

static void check(int ok, const char *what)
{
    if (!ok) {
        printf("FAILED: %s\n", what);
        failures++;
    }
}

/* A whole file as a 0-terminated string (malloc'd), or NULL. */
static char *read_file(const char *path)
{
    FILE *f = fopen(path, "r");
    if (!f)
        return NULL;
    size_t cap = 256, len = 0;
    char *buf = malloc(cap);
    size_t n;
    while (buf && (n = fread(buf + len, 1, cap - len - 1, f)) > 0) {
        len += n;
        if (len + 1 == cap)
            buf = realloc(buf, cap *= 2);
    }
    fclose(f);
    if (buf)
        buf[len] = '\0';
    return buf;
}

static double number(const cJSON *obj, const char *key)
{
    return cJSON_GetNumberValue(cJSON_GetObjectItemCaseSensitive(obj, key));
}

/* "[[[...]]]" with `depth` levels. */
static char *nested(int depth)
{
    char *s = malloc((size_t)depth * 2 + 1);
    for (int i = 0; i < depth; i++) {
        s[i] = '[';
        s[depth * 2 - 1 - i] = ']';
    }
    s[depth * 2] = '\0';
    return s;
}

int main(void)
{
    printf("cJSON %s, nesting limit %d\n", cJSON_Version(), CJSON_NESTING_LIMIT);

    /* 1. Parse a file from the drive. */
    char *text = read_file("/sample.json");
    check(text != NULL, "read /sample.json");
    cJSON *doc = text ? cJSON_Parse(text) : NULL;
    check(doc != NULL, "parse /sample.json");
    if (!doc)
        return 1;

    const cJSON *name = cJSON_GetObjectItemCaseSensitive(doc, "name");
    check(cJSON_IsString(name) && !strcmp(name->valuestring, "LeptOS"), "a string");
    check(number(doc, "version") == 1, "an integer");
    check(number(doc, "pi") == 3.14, "a fraction (strtod)");
    check(number(doc, "huge") == 1e300, "an exponent");
    double nz = number(doc, "negative_zero");
    check(nz == 0 && signbit(nz), "-0 keeps its sign while parsed");

    /* JSON does not limit numbers, but cJSON keeps them as doubles: 2^53 + 1
       has no exact double and becomes 2^53. */
    double big = number(doc, "big_integer");
    check(big == 9007199254740992.0, "2^53 + 1 rounds to 2^53 (a double)");

    /* "\u00e9" and the surrogate pair "\ud83d\udc00" (U+1F400, a rat)
       become UTF-8 bytes. */
    const cJSON *mascot = cJSON_GetObjectItemCaseSensitive(doc, "mascot");
    check(cJSON_IsString(mascot) &&
          !strcmp(mascot->valuestring, "rat \xc3\xa9 \xf0\x9f\x90\x80"),
          "Unicode escapes become UTF-8");

    const cJSON *features = cJSON_GetObjectItemCaseSensitive(doc, "features");
    check(cJSON_IsArray(features) && cJSON_GetArraySize(features) == 3, "an array");
    const cJSON *drive = cJSON_GetObjectItemCaseSensitive(doc, "drive");
    check(cJSON_IsObject(drive) && number(drive, "block_size") == 4096, "a nested object");
    check(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(drive, "directories")), "true");
    check(cJSON_IsNull(cJSON_GetObjectItemCaseSensitive(drive, "permissions")), "null");
    printf("parsed %zu bytes: big_integer = %.0f, negative_zero = %g\n", strlen(text), big, nz);

    /* 2. Change it, write it out, read it back, compare. */
    cJSON_SetNumberValue(cJSON_GetObjectItemCaseSensitive(doc, "version"), 2);
    cJSON_AddBoolToObject(doc, "tested", 1);
    cJSON_AddItemToArray(cJSON_GetObjectItemCaseSensitive(doc, "features"),
                         cJSON_CreateString("json"));
    char *out = cJSON_PrintUnformatted(doc);
    FILE *f = fopen("/sample.out.json", "w");
    check(out && f && fputs(out, f) >= 0 && fclose(f) == 0, "write /sample.out.json");
    char *back_text = read_file("/sample.out.json");
    cJSON *back = back_text ? cJSON_Parse(back_text) : NULL;
    check(back && cJSON_Compare(doc, back, 1), "the written file reads back the same");
    printf("written and read back: %s\n", out ? out : "(nothing)");
    unlink("/sample.out.json");

    /* 3. Broken JSON must be refused, with the place where it broke. */
    static const char *const bad[] = {
        "{\"a\":}", "[1, 2", "{\"a\" 1}", "\"\\ud800\"", "tru", "[1,]", "",
    };
    int refused = 0;
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        cJSON *j = cJSON_Parse(bad[i]);
        if (!j)
            refused++;
        else
            printf("accepted bad input: %s\n", bad[i]);
        cJSON_Delete(j);
    }
    check(refused == (int)(sizeof(bad) / sizeof(bad[0])), "broken JSON is refused");

    /* 4. Nesting: up to the limit works (parse, print, free); one more is
          refused instead of overflowing the stack. */
    char *ok_text = nested(CJSON_NESTING_LIMIT);
    cJSON *deep = cJSON_Parse(ok_text);
    char *deep_out = deep ? cJSON_PrintUnformatted(deep) : NULL;
    check(deep_out && !strcmp(deep_out, ok_text), "nesting at the limit: parse and print");
    char *too_deep = nested(CJSON_NESTING_LIMIT + 1);
    check(cJSON_Parse(too_deep) == NULL, "nesting over the limit is refused");
    printf("broken inputs refused: %d of %zu; %d levels accepted, %d refused\n", refused,
           sizeof(bad) / sizeof(bad[0]), CJSON_NESTING_LIMIT, CJSON_NESTING_LIMIT + 1);

    cJSON_free(deep_out);
    cJSON_Delete(deep);
    cJSON_free(out);
    cJSON_Delete(back);
    cJSON_Delete(doc);
    free(ok_text);
    free(too_deep);
    free(back_text);
    free(text);

    if (failures) {
        printf("%d cJSON check(s) FAILED\n", failures);
        return 1;
    }
    printf("all cJSON checks passed\n");
    return 0;
}
