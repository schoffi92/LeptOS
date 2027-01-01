#!/usr/bin/env python3
"""intl-check.py - lib/intl.c against two other readers (make intl-check).

    intl-check.py <intl-check> <intl-check-glibc> <work dir>

Writes test catalogs (.po) in several languages, whose plural rules cover
what Plural-Forms expressions use, compiles each with msgfmt three ways
(with a hash table, without one so the binary search is used, and in the
other byte order), and asks the same questions of lib/intl.c (through
tools/intl-check), of the build machine's glibc (GNU's own gettext, the
same driver built against it) and of Python's gettext. Every answer must
be the same. A few questions Python answers otherwise go to glibc only (see
GLIBC_ONLY). Then lib/intlfmt.c's numbers, sizes and dates in the
languages of src/lang, against what each language writes (FORMATS), and
its calendar against Python's. Prints a summary; exit 1 on a difference.
"""

import gettext
import os
import subprocess
import sys

DOMAIN = "check"

# language: (Plural-Forms, forms of "%d file", Open, menu|Open, state|Open)
LANGS = {
    "hu": ("nplurals=2; plural=(n != 1);", ["%d fájl", "%d fájl"], "Megnyitás", "Megnyitás…", "Nyitva"),
    "fr": ("nplurals=2; plural=(n > 1);", ["%d fichier", "%d fichiers"], "Ouvrir", "Ouvrir…", "Ouvert"),
    "pl": ("nplurals=3; plural=(n==1 ? 0 : n%10>=2 && n%10<=4 && (n%100<10 || n%100>=20) ? 1 : 2);",
           ["%d plik", "%d pliki", "%d plików"], "Otwórz", "Otwórz…", "Otwarte"),
    "ru": ("nplurals=3; plural=(n%10==1 && n%100!=11 ? 0 : n%10>=2 && n%10<=4 && (n%100<10 || n%100>=20) ? 1 : 2);",
           ["%d файл", "%d файла", "%d файлов"], "Открыть", "Открыть…", "Открыто"),
    "ar": ("nplurals=6; plural=(n==0 ? 0 : n==1 ? 1 : n==2 ? 2 : n%100>=3 && n%100<=10 ? 3 : n%100>=11 ? 4 : 5);",
           ["لا ملفات", "ملف", "ملفان", "%d ملفات", "%d ملفًا", "%d ملف"], "فتح", "فتح…", "مفتوح"),
    "ja": ("nplurals=1; plural=0;", ["%d 個のファイル"], "開く", "開く…", "開いている"),
    # Made up, to exercise * + and spacing: 4 forms.
    "xx": ("nplurals=4; plural= ( (n % 3 == 0) + (n>5) *2 ) ;", ["a%d", "b%d", "c%d", "d%d"], "xOpen", "xMenu", "xState"),
    # Unary ! alone, and in a sum (Python reads "!a + b" as "not (a + b)":
    # "ww" is asked of glibc only).
    "yy": ("nplurals=2; plural=!(n % 2);", ["odd %d", "even %d"], "yOpen", "yMenu", "yState"),
    "ww": ("nplurals=4; plural= ( !(n % 3) + (n>5) *2 ) ;", ["a%d", "b%d", "c%d", "d%d"], "wOpen", "wMenu", "wState"),
    # No Plural-Forms line at all: n != 1.
    "zz": (None, ["one %d", "many %d"], "zOpen", "zMenu", "zState"),
}
FILLERS = 300


def q(s):
    return '"' + s.replace("\\", "\\\\").replace('"', '\\"').replace("\n", "\\n") + '"'


def write_po(path, lang, spec):
    plural, forms, open_, menu, state = spec
    out = ['msgid ""', 'msgstr ""', q("Project-Id-Version: intl-check\n"),
           q("PO-Revision-Date: 2026-12-15 00:00+0000\n"), q("Last-Translator: intl-check\n"),
           q("Language-Team: intl-check\n"), q("MIME-Version: 1.0\n"),
           q("Content-Type: text/plain; charset=UTF-8\n"), q("Content-Transfer-Encoding: 8bit\n")]
    if plural:
        out.append(q("Plural-Forms: " + plural + "\n"))
    out.append(q("Language: " + lang + "\n"))
    out.append("")

    def entry(msgid, msgstr, ctx=None):
        if ctx:
            out.append("msgctxt " + q(ctx))
        out.extend(["msgid " + q(msgid), "msgstr " + q(msgstr), ""])

    def pentry(msgid, plural_id, strs, ctx=None):
        if ctx:
            out.append("msgctxt " + q(ctx))
        out.extend(["msgid " + q(msgid), "msgid_plural " + q(plural_id)])
        out.extend("msgstr[%d] %s" % (i, q(s)) for i, s in enumerate(strs))
        out.append("")

    entry("Open", open_)
    entry("Open", menu, "menu")
    entry("Open", state, "state")
    entry("Line one\nLine two", "[%s] one\n[%s] two" % (lang, lang))
    entry("Quote \" and backslash \\", "[%s] \" \\" % lang)
    entry("Save as…", "[%s] …" % lang)
    entry("Untranslated", "")
    out += ["#, fuzzy", "msgid " + q("Fuzzy"), "msgstr " + q("[%s] fuzzy" % lang), ""]
    pentry("%d file", "%d files", forms)
    pentry("%d item", "%d items", ["[%s] item%d" % (lang, i) for i in range(len(forms))], "menu")
    for i in range(FILLERS):
        entry("Filler %d" % i, "[%s] filler %d" % (lang, i))
    with open(path, "w", encoding="utf-8") as f:
        f.write("\n".join(out))


MSGIDS = ["Open", "Line one\nLine two", "Quote \" and backslash \\", "Save as…", "Untranslated", "Fuzzy",
          "Not in the catalog", "", "Filler 0", "Filler 150", "Filler 299", "Filler 300"]
# Asked of glibc only: gettext("%d file"), the msgid of a plural entry (GNU's
# C libintl, and ours, answer with its first form; Python's gettext does not
# find it), and the language "ww".
GLIBC_ONLY_MSGIDS = ["%d file"]
GLIBC_ONLY_LANGS = ["ww"]
COUNTS = list(range(0, 130)) + [1000, 1001, 1002, 1005, 1011, 1012, 1021, 1022, 1111, 10000, 1000000, 4294967295]
CONTEXTS = [("menu", "Open"), ("state", "Open"), ("other", "Open"), ("menu", "Save as…")]


def queries(codes):
    """The questions, and for each whether Python is asked too."""
    qs, py = [], []

    def ask(q, python=True):
        qs.append(q)
        py.append(python)

    for code in codes:
        only = code.split("_")[0] in GLIBC_ONLY_LANGS
        ask(("L", code))                # (Python follows every language switch)
        for m in MSGIDS:
            if m:                       # gettext("") is the header: not compared
                ask(("g", m), not only)
        for m in GLIBC_ONLY_MSGIDS:
            ask(("g", m), False)
        for n in COUNTS:
            ask(("n", "%d file", "%d files", str(n)), not only)
            ask(("n", "%d thing", "%d things", str(n)), not only)
        for c, m in CONTEXTS:
            ask(("p", c, m), not only)
        for n in COUNTS[:30] + COUNTS[-6:]:
            ask(("q", "menu", "%d item", "%d items", str(n)), not only)
            ask(("q", "state", "%d item", "%d items", str(n)), not only)
    return qs, py


def python_answers(localedir, qs, py):
    out, t = [], None
    for x, ask in zip(qs, py):
        if not ask:
            out.append(None)
        elif x[0] == "L":
            code = x[1].split(".")[0].split(":")[0]
            base = code.split("_")[0]
            t = gettext.translation(DOMAIN, localedir, languages=[code, base], fallback=True)
            out.append(code)
        elif x[0] == "g":
            out.append(t.gettext(x[1]))
        elif x[0] == "n":
            out.append(t.ngettext(x[1], x[2], int(x[3])))
        elif x[0] == "p":
            out.append(t.pgettext(x[1], x[2]))
        elif x[0] == "q":
            out.append(t.npgettext(x[1], x[2], x[3], int(x[4])))
    return [a.replace("\n", "\\n") if a is not None else None for a in out]


def run(binary, localedir, qs):
    # One query a line: a backslash or newline in a field goes as \\ or \n.
    text = "".join("\t".join(f.replace("\\", "\\\\").replace("\n", "\\n") for f in x) + "\n" for x in qs)
    return subprocess.run([binary, localedir, DOMAIN], input=text.encode("utf-8"),
                          stdout=subprocess.PIPE, check=True).stdout.decode("utf-8").split("\n")[:-1]


def compare(label, qs, got, want):
    """The number of answers in want (None: not asked) that got differs from."""
    if len(got) != len(want):
        print("intl-check: %s: %d answers, expected %d" % (label, len(got), len(want)))
        return 1
    diffs = [(qs[i], got[i], want[i]) for i in range(len(want)) if want[i] is not None and got[i] != want[i]]
    for x, g, w in diffs[:10]:
        print("intl-check: %s: %r: got %r, expected %r" % (label, x, g, w))
    asked = sum(w is not None for w in want)
    print("intl-check: %-24s %5d queries, %d different" % (label, asked, len(diffs)))
    return len(diffs)


# ---- lib/intlfmt.c: numbers, sizes, dates (ours only) ----------------------

TUE = "2026 12 15 15 4 5"       # a Tuesday afternoon
MON = "2026 1 5 0 7 3"          # a Monday, just after midnight
FORMATS = {
    "en_US": [
        (("N", "1234567"), "1,234,567"), (("N", "-1234"), "-1,234"), (("N", "0"), "0"),
        (("N", "999"), "999"), (("N", "-9223372036854775808"), "-9,223,372,036,854,775,808"),
        (("X", "31415", "2"), "314.15"), (("X", "-5", "2"), "-0.05"), (("X", "1234567", "1"), "123,456.7"),
        (("X", "42", "0"), "42"),
        (("Z", "0"), "0 B"), (("Z", "512"), "512 B"), (("Z", "1023"), "1,023 B"), (("Z", "1024"), "1.0 KiB"),
        (("Z", "1536"), "1.5 KiB"), (("Z", "10485760"), "10.0 MiB"), (("Z", "104805171"), "99.9 MiB"),
        (("Z", "104857600"), "100 MiB"), (("Z", "5497558138880"), "5.0 TiB"),
        (("Z", "2199023255552000"), "2,000 TiB"),
        (("T", "%x", TUE), "12/15/2026"), (("T", "%L", TUE), "Tuesday, December 15, 2026"),
        (("T", "%X", TUE), "3:04:05 PM"), (("T", "%R", TUE), "3:04 PM"), (("T", "%a %R", TUE), "Tue 3:04 PM"),
        (("T", "%X", MON), "12:07:03 AM"), (("T", "%b %-d", MON), "Jan 5"),
        (("T", "%y|%-m|%%|%q|%I", MON), "26|1|%|%q|12"), (("T", "%A %B", MON), "Monday January"),
        (("W",), "0"),
    ],
    "en_GB": [
        (("T", "%x", TUE), "15/12/2026"), (("T", "%L", TUE), "Tuesday 15 December 2026"),
        (("T", "%X", TUE), "15:04:05"), (("T", "%R", MON), "00:07"), (("W",), "1"),
    ],
    "de_DE": [
        (("N", "1234567"), "1.234.567"), (("X", "31415", "2"), "314,15"), (("Z", "1536"), "1,5 KiB"),
        (("Z", "1023"), "1.023 B"), (("T", "%x", TUE), "15.12.2026"),
        (("T", "%L", TUE), "Dienstag, 15. Dezember 2026"), (("T", "%X", TUE), "15:04:05"),
        (("T", "%R", TUE), "15:04"), (("T", "%a %R", TUE), "Di. 15:04"), (("T", "%H %p", TUE), "15"),
        (("T", "%B", "2026 3 1 0 0 0"), "März"), (("W",), "1"),
    ],
    "fr_FR": [
        (("N", "1234567"), "1 234 567"), (("X", "31415", "2"), "314,15"), (("Z", "1536"), "1,5 Kio"),
        (("Z", "512"), "512 o"), (("T", "%x", TUE), "15/12/2026"), (("T", "%L", TUE), "mardi 15 décembre 2026"),
        (("T", "%R", TUE), "15:04"), (("T", "%a %R", TUE), "mar. 15:04"), (("W",), "1"),
    ],
    "hu_HU": [
        (("N", "1234567"), "1 234 567"), (("Z", "1536"), "1,5 KiB"), (("T", "%x", TUE), "2026. 12. 15."),
        (("T", "%L", TUE), "2026. december 15., kedd"), (("T", "%X", TUE), "15:04:05"),
        (("T", "%a %R", TUE), "K 15:04"), (("T", "%L", MON), "2026. január 5., hétfő"), (("W",), "1"),
    ],
    # A bare language and a country without a file use <lang>_<LANG>.txt;
    # a language without one gets en_US's rules.
    "de": [(("T", "%x", TUE), "15.12.2026")],
    "de_AT": [(("T", "%x", TUE), "15.12.2026")],
    "hu": [(("T", "%x", TUE), "2026. 12. 15.")],
    "pt_BR": [(("T", "%x", TUE), "12/15/2026"), (("N", "1234567"), "1,234,567")],
}
# Seconds since 1970: the calendar, against Python's.
UNIX = [0, 59, 86399, 86400, 951782400, 951868799, 1709164800, 1709251199, 1781535845,
        4102444799, 4107542400, 253402300799]


def format_check(ours, langdir):
    import datetime
    qs, want = [], []
    for lang, cases in FORMATS.items():
        qs.append(("L", lang))
        want.append(lang)
        for q, w in cases:
            qs.append(q)
            want.append(w)
    qs.append(("L", "en_US"))            # (the weekday names below are English)
    want.append("en_US")
    for u in UNIX:
        qs.append(("U", str(u), "%Y-%m-%d %H:%M:%S %A"))
        d = datetime.datetime(1970, 1, 1) + datetime.timedelta(seconds=u)
        want.append(d.strftime("%Y-%m-%d %H:%M:%S ") + ["Sunday", "Monday", "Tuesday", "Wednesday",
                                                         "Thursday", "Friday", "Saturday"][(d.weekday() + 1) % 7])
    env = dict(os.environ, INTL_LANG_DIR=langdir)
    text = "".join("\t".join(x) + "\n" for x in qs)
    got = subprocess.run([ours, "/nonexistent", DOMAIN], input=text.encode("utf-8"), env=env,
                         stdout=subprocess.PIPE, check=True).stdout.decode("utf-8").split("\n")[:-1]
    return compare("formats (src/lang)", qs, got, want)


def main():
    ours, glibc, work = sys.argv[1], sys.argv[2], sys.argv[3]
    codes = ["hu_HU.UTF-8", "fr_FR", "pl_PL", "ru", "ar_EG", "ja_JP", "xx_XX", "yy", "ww", "zz", "de_DE", "hu"]
    qs, py = queries(codes)
    variants = {"hash": [], "nohash": ["--no-hash"], "bigendian": ["--endianness=big"]}
    bad = 0
    for name, flags in variants.items():
        localedir = os.path.join(work, name)
        for lang, spec in LANGS.items():
            d = os.path.join(localedir, lang, "LC_MESSAGES")
            os.makedirs(d, exist_ok=True)
            po = os.path.join(work, lang + ".po")
            write_po(po, lang, spec)
            check = ["-c"] if spec[0] else []
            subprocess.run(["msgfmt"] + check + flags + ["-o", os.path.join(d, DOMAIN + ".mo"), po], check=True)
        got = run(ours, localedir, qs)
        bad += compare(name + ": glibc", qs, got, run(glibc, localedir, qs))
        bad += compare(name + ": Python", qs, got, python_answers(localedir, qs, py))
    # lib/intlfmt.c with the language files of src/lang.
    bad += format_check(ours, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "src", "lang"))
    if bad:
        print("intl-check: FAIL")
        return 1
    print("intl-check: OK (lib/intl.c, glibc and Python's gettext agree; lib/intlfmt.c as expected)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
