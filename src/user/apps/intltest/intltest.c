/*
 * intltest - message translation (lib/intl.c through /lib/libintl.so) on
 * LeptOS.
 *
 * The catalogs are the tests pack's own, as any pack carries them (mk/locale.mk):
 * /apps/tests/locale/<lang>/LC_MESSAGES/tests.mo, compiled by msgfmt from
 * src/packs/tests/locale/<lang>.po when the pack is built: Hungarian as
 * "hu" (so hu_HU must fall back to it) and Polish as "pl_PL" (three plural
 * forms). The checks: translations, contexts, plural forms,
 * the language chosen by intl_set_language and by LANGUAGE, a language
 * without a catalog (English comes back), a domain without one, and the
 * user's own language. The full comparison with GNU's gettext is on the
 * build machine (make intl-check).
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <libintl.h>

#define _(s) gettext(s)
#define DIR "/apps/tests/locale"

static int failures;

static void same(const char *got, const char *want, const char *what)
{
    if (strcmp(got, want) != 0) {
        printf("FAILED: %s: \"%s\", expected \"%s\"\n", what, got, want);
        failures++;
    }
}

static const char *files(unsigned long n)
{
    return ngettext("%lu file", "%lu files", n);
}

int main(void)
{
    same(bindtextdomain("tests", DIR), DIR, "bindtextdomain");
    same(textdomain("tests"), "tests", "textdomain");

    /* Hungarian: hu_HU finds the catalog in hu/. */
    intl_set_language("hu_HU.UTF-8");
    same(intl_language(), "hu_HU", "the language");
    same(_("Open"), "Megnyitás", "hu: gettext");
    same(_("Not translated"), "Not translated", "hu: not in the catalog");
    same(pgettext("door", "Open"), "Nyitva", "hu: pgettext");
    same(pgettext("nothing", "Open"), "Open", "hu: pgettext, another context");
    same(files(1), "%lu fájl", "hu: ngettext 1");
    same(files(5), "%lu fájl", "hu: ngettext 5");
    same(npgettext("selection", "%lu item", "%lu items", 3), "%lu elem kijelölve",
         "hu: npgettext");
    same(dgettext("nosuchdomain", "Open"), "Open", "a domain without catalogs");

    /* Polish: three forms. */
    intl_set_language("pl_PL");
    static const struct { unsigned long n; const char *form; } pl[] = {
        { 0, "%lu plików" }, { 1, "%lu plik" }, { 2, "%lu pliki" }, { 4, "%lu pliki" },
        { 5, "%lu plików" }, { 12, "%lu plików" }, { 22, "%lu pliki" }, { 25, "%lu plików" },
        { 112, "%lu plików" }, { 1002, "%lu pliki" },
    };
    for (size_t i = 0; i < sizeof pl / sizeof pl[0]; i++) {
        char what[48];
        snprintf(what, sizeof what, "pl: ngettext %lu", pl[i].n);
        same(files(pl[i].n), pl[i].form, what);
    }
    same(_("Open"), "Otwórz", "pl: gettext");

    /* No catalog for French: English. */
    intl_set_language("fr_FR");
    same(_("Open"), "Open", "fr: English");
    same(files(1), "%lu file", "fr: English singular");
    same(files(2), "%lu files", "fr: English plural");

    /* LANGUAGE, when nothing was set. */
    setenv("LANGUAGE", "hu:de", 1);
    intl_set_language(NULL);
    same(intl_language(), "hu", "LANGUAGE");
    same(_("Open"), "Megnyitás", "LANGUAGE: gettext");

    /* Without it, the user's language (Appearance; en_US by default). */
    unsetenv("LANGUAGE");
    intl_set_language(NULL);
    const char *user = intl_language();
    if (!user[0] || strchr(user, '.')) {
        printf("FAILED: the user's language \"%s\"\n", user);
        failures++;
    }
    printf("intltest: the user's language is %s; \"Open\" is \"%s\"\n", user, _("Open"));

    if (failures) {
        printf("%d translation check(s) FAILED\n", failures);
        return 1;
    }
    printf("all translation checks passed\n");
    return 0;
}
