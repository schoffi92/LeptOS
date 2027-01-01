/*
 * intlsystest - the system's translations, through the native build of
 * lib/intl.c (intltest checks libintl.so with catalogs of its own).
 *
 * The catalogs are the ones the build installs in /usr/share/locale from
 * src/locale (mk/locale.mk): msgbox's in Hungarian, German and French.
 * Checks a word in each, de_AT falling back to de, a language without
 * catalogs (English), the domain set with textdomain, and that the user's
 * language is worked out (LOCALAPPDATA/locale, LANG: user_lang). And a few
 * numbers and dates, from the language files (lib/intlfmt.c).
 */

#include "rat.h"
#include "libintl.h"

static int failures;

static void same(const char *got, const char *want, const char *what)
{
    if (strcmp(got, want) != 0) {
        rat_printf("intlsystest: FAILED %s: \"%s\", expected \"%s\"\n", what, got, want);
        failures++;
    }
}

int main(void)
{
    static const struct { const char *lang, *cancel, *warning; } want[] = {
        { "hu_HU", "Mégse", "Figyelmeztetés" },
        { "de_DE", "Abbrechen", "Warnung" },
        { "de_AT", "Abbrechen", "Warnung" },       /* no de_AT catalog: de */
        { "fr_FR", "Annuler", "Avertissement" },
        { "en_US", "Cancel", "Warning" },          /* English: no catalog at all */
        { "pt_BR", "Cancel", "Warning" },          /* a language without catalogs */
    };
    for (unsigned i = 0; i < sizeof want / sizeof want[0]; i++) {
        intl_set_language(want[i].lang);
        same(dgettext("msgbox", "Cancel"), want[i].cancel, want[i].lang);
        same(dgettext("msgbox", "Warning"), want[i].warning, want[i].lang);
    }

    intl_set_language("hu_HU");
    textdomain("inputbox");
    same(gettext("Input"), "Bevitel", "textdomain");
    same(gettext("Warning"), "Warning", "another domain's string");

    /* Formats, from the language files in /usr/share/system/lang (the full
       table is make intl-check's). */
    char b[64];
    struct intl_time tue = { 2026, 12, 15, 15, 4, 5 };
    intl_set_language("de_DE");
    same(intl_number(b, sizeof b, 1234567), "1.234.567", "de: number");
    same(intl_date_long(b, sizeof b, &tue), "Dienstag, 15. Dezember 2026", "de: long date");
    intl_set_language("hu_HU");
    same(intl_strftime(b, sizeof b, "%x %a %R", &tue), "2026. 12. 15. K 15:04", "hu: date and time");
    intl_set_language("fr");
    same(intl_size(b, sizeof b, 1536), "1,5 Kio", "fr: size");
    intl_set_language("en_US");
    same(intl_time_str(b, sizeof b, &tue, 1), "3:04:05 PM", "en_US: time");
    intl_set_language("pt_BR");
    same(intl_date(b, sizeof b, &tue), "12/15/2026", "no language file: en_US");

    intl_set_language(NULL);
    const char *user = intl_language();
    if (!user[0])
        same(user, "(a language)", "the user's language");

    if (failures) {
        rat_printf("intlsystest: %d check(s) FAILED\n", failures);
        return 1;
    }
    rat_printf("intlsystest: all passed (the user's language: %s; Cancel is \"%s\")\n", user,
               dgettext("msgbox", "Cancel"));
    return 0;
}
