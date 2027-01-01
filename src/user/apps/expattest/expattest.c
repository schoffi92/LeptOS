/*
 * expattest - libexpat.so: a document read in pieces of every size, with
 * namespaces, entities and CDATA; other encodings; errors with their line;
 * and entities that grow without end, which expat must refuse.
 */
#include <expat.h>
#include <stdio.h>
#include <string.h>

static int failures;
static char out[2048];

static void check(int ok, const char *what, const char *got)
{
    printf("expattest: %s %s%s%s%s\n", ok ? "PASS" : "FAIL", what, ok ? "" : " (got ", ok ? "" : got, ok ? "" : ")");
    failures += !ok;
}

static void add(const char *s, int n)
{
    size_t k = strlen(out);
    snprintf(out + k, sizeof out - k, "%.*s", n, s);
}

static void on_start(void *u, const XML_Char *name, const XML_Char **at)
{
    (void)u;
    add("<", 1);
    add(name, (int)strlen(name));
    for (; at[0]; at += 2) {
        add(" ", 1);
        add(at[0], (int)strlen(at[0]));
        add("=", 1);
        add(at[1], (int)strlen(at[1]));
    }
    add(">", 1);
}

static void on_end(void *u, const XML_Char *name)
{
    (void)u, (void)name;
    add("</>", 3);
}

static void on_text(void *u, const XML_Char *s, int n)
{
    (void)u;
    add(s, n);
}

/* Parse n bytes, `step` at a time; the error, 0 for none. */
static enum XML_Error parse(const char *doc, size_t n, size_t step, unsigned long *line)
{
    XML_Parser p = XML_ParserCreateNS(NULL, '|');
    enum XML_Error e = XML_ERROR_NONE;
    out[0] = '\0';
    XML_SetElementHandler(p, on_start, on_end);
    XML_SetCharacterDataHandler(p, on_text);
    for (size_t i = 0; i <= n && e == XML_ERROR_NONE; i += step) {
        size_t k = n - i < step ? n - i : step;
        if (XML_Parse(p, doc + i, (int)k, i + step > n) == XML_STATUS_ERROR)
            e = XML_GetErrorCode(p);
    }
    if (line)
        *line = XML_GetCurrentLineNumber(p);
    XML_ParserFree(p);
    return e;
}

int main(void)
{
    static const char doc[] =
        "<?xml version='1.0' encoding='UTF-8'?>\n<!DOCTYPE d [<!ENTITY hare \"nyúl\">]>\n"
        "<o:d xmlns:o='urn:office' xmlns='urn:text' o:v='1'><p s=\"a&amp;b\">egy &hare; &#x263A;</p><![CDATA[<&>]]></o:d>";
    static const char want[] = "<urn:office|d urn:office|v=1><urn:text|p s=a&b>egy nyúl ☺</><&></>";
    int same = 1;
    for (size_t step = 1; step <= sizeof doc; step++)
        same &= parse(doc, sizeof doc - 1, step, NULL) == XML_ERROR_NONE && !strcmp(out, want);
    check(same, "namespaces, attributes, entities and CDATA, in pieces of every size", out);

    static const char latin[] = "<?xml version='1.0' encoding='ISO-8859-1'?><a>\xe1rv\xedz</a>";
    check(parse(latin, sizeof latin - 1, 4096, NULL) == 0 && !strcmp(out, "<a>árvíz</>"), "Latin-1 becomes UTF-8", out);
    static const char wide[] = "\xff\xfe<\0a\0>\0\x41\x01<\0/\0a\0>\0";
    check(parse(wide, sizeof wide - 1, 4096, NULL) == 0 && !strcmp(out, "<a>Ł</>"), "UTF-16 becomes UTF-8", out);

    unsigned long line = 0;
    enum XML_Error e = parse("<a>\n<b>\n</a>", 12, 4096, &line);
    check(e == XML_ERROR_TAG_MISMATCH && line == 3, "a wrong end tag, with its line", XML_ErrorString(e));
    e = parse("<a>", 3, 4096, NULL);
    check(e == XML_ERROR_NO_ELEMENTS, "a document cut off", XML_ErrorString(e));

    /* "Billion laughs": 10 entities, each ten times the one before. */
    static char laugh[4096];
    int n = snprintf(laugh, sizeof laugh, "<!DOCTYPE l [<!ENTITY a0 \"%0100d\">", 0);
    for (int i = 1; i < 10; i++) {
        n += snprintf(laugh + n, sizeof laugh - (size_t)n, "<!ENTITY a%d \"", i);
        for (int k = 0; k < 10; k++)
            n += snprintf(laugh + n, sizeof laugh - (size_t)n, "&a%d;", i - 1);
        n += snprintf(laugh + n, sizeof laugh - (size_t)n, "\">");
    }
    n += snprintf(laugh + n, sizeof laugh - (size_t)n, "]><l>&a9;</l>");
    e = parse(laugh, (size_t)n, 4096, NULL);
    check(e == XML_ERROR_AMPLIFICATION_LIMIT_BREACH, "entities that grow without end are refused", XML_ErrorString(e));

    printf("expattest: %s (%s)\n", failures ? "FAILED" : "all passed", XML_ExpatVersion());
    return failures != 0;
}
