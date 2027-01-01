# tools/mkfont/font4x8_unicode.py - writes the part of src/include/rat/font4x8.h
# beyond ASCII: the accented letters (each a base letter + a mark, from
# Unicode's decompositions, composed at run time by font4x8_row_cp) and the
# hand-drawn glyphs below. Edit the drawings here and run it again:
#   python3 tools/mkfont/font4x8_unicode.py
# (It replaces the section in place; the code after it is left alone.)
import unicodedata
import os
R = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..") + "/"
P = R + "src/include/rat/font4x8.h"

MARKS = ['NONE', 'ACUTE', 'GRAVE', 'CIRC', 'TILDE', 'DIAER', 'RING', 'MACRON', 'BREVE',
         'DOT', 'CARON', 'DACUTE', 'CEDILLA', 'OGONEK']
UMARK = {   # combining mark -> our mark
    0x301: 'ACUTE', 0x300: 'GRAVE', 0x302: 'CIRC', 0x303: 'TILDE', 0x308: 'DIAER',
    0x30A: 'RING', 0x304: 'MACRON', 0x306: 'BREVE', 0x307: 'DOT', 0x30C: 'CARON',
    0x30B: 'DACUTE', 0x327: 'CEDILLA', 0x328: 'OGONEK', 0x326: 'CEDILLA',  # comma below
}
composed = []
for cp in list(range(0xC0, 0x100)) + list(range(0x100, 0x180)):
    d = unicodedata.decomposition(chr(cp)).split()
    if len(d) != 2 or d[0].startswith('<'):
        continue
    base, mark = int(d[0], 16), int(d[1], 16)
    if base > 0x7F or mark not in UMARK:
        continue
    m = UMARK[mark]
    if cp == 0x123:                 # g with cedilla: a comma above (g has a tail)
        m = 'ACUTE'
    composed.append((cp, chr(base), m))

EXTRA = {   # hand-drawn: 8 rows of 3 pixels
    0xA0: "... ... ... ... ... ... ... ...",
    0xA1: "... .#. ... .#. .#. .#. ... ...",
    0xA2: "... .#. .## #.. .## .#. ... ...",
    0xA3: "... .## .#. ### .#. ### ... ...",
    0xA4: "... #.# .#. #.# .#. #.# ... ...",
    0xA5: "... #.# .#. ### .#. .#. ... ...",
    0xA6: "... .#. .#. ... .#. .#. ... ...",
    0xA7: "... .## .#. #.# .#. ##. ... ...",
    0xA8: "... #.# ... ... ... ... ... ...",
    0xA9: "... ### #.. #.. ### ... ... ...",
    0xAA: "... .## #.# .## ... ### ... ...",
    0xAB: "... ... .## ##. .## ... ... ...",
    0xAC: "... ... ... ### ..# ... ... ...",
    0xAD: "... ... ... ### ... ... ... ...",
    0xAE: "... ### ##. #.# ### ... ... ...",
    0xAF: "### ... ... ... ... ... ... ...",
    0xB0: "... .#. #.# .#. ... ... ... ...",
    0xB1: "... .#. ### .#. ... ### ... ...",
    0xB2: "... ##. .#. ### ... ... ... ...",
    0xB3: "... ##. .## ##. ... ... ... ...",
    0xB4: "... ..# .#. ... ... ... ... ...",
    0xB5: "... ... #.# #.# #.# ### #.. #..",
    0xB6: "... ### ### .## .## .## ... ...",
    0xB7: "... ... ... .#. ... ... ... ...",
    0xB8: "... ... ... ... ... .#. ##. ...",
    0xB9: "... .#. ##. .#. ... ... ... ...",
    0xBA: "... .#. #.# .#. ... ### ... ...",
    0xBB: "... ... ##. .## ##. ... ... ...",
    0xBF: "... .#. ... .#. #.. .## ... ...",
    0xC6: "... .## ##. ### ##. ### ... ...",
    0xD0: "... ##. #.# ### #.# ##. ... ...",
    0xD7: "... ... #.# .#. #.# ... ... ...",
    0xD8: "... .## #.# #.# #.# ##. ... ...",
    0xDE: "... #.. ##. #.# ##. #.. ... ...",
    0xDF: "... .#. #.# ##. #.# ##. #.. ...",
    0xE6: "... ... ### .## ##. ### ... ...",
    0xF0: "... .## .#. .## #.# .#. ... ...",
    0xF7: "... .#. ... ### ... .#. ... ...",
    0xF8: "... ... .## #.# #.# ##. ... ...",
    0xFE: "... #.. ##. #.# #.# ##. #.. #..",
    0x110: "... ##. #.# ### #.# ##. ... ...",
    0x111: "... .## .## #.# #.# .## ... ...",
    0x126: "... #.# ### ### #.# #.# ... ...",
    0x127: "... ##. ##. #.# #.# #.# ... ...",
    0x131: "... ... ... .#. .#. .#. ... ...",
    0x138: "... ... #.# ##. ##. #.# ... ...",
    0x141: "... #.. #.. ##. #.. ### ... ...",
    0x142: "... ##. .#. .## .#. ### ... ...",
    0x152: "... .## #.# ### #.# .## ... ...",
    0x153: "... ... .## ### ##. ### ... ...",
    0x2C6: "... .#. #.# ... ... ... ... ...",
    0x2C7: "... #.# .#. ... ... ... ... ...",
    0x2D8: "... #.# ### ... ... ... ... ...",
    0x2D9: "... ... .#. ... ... ... ... ...",
    0x2DA: "... .#. #.# .#. ... ... ... ...",
    0x2DB: "... ... ... ... ... .#. ..# ...",
    0x2DC: "... ##. .## ... ... ... ... ...",
    0x2DD: "... #.# #.# ... ... ... ... ...",
    0x2013: "... ... ... ### ... ... ... ...",
    0x2014: "... ... ... ### ... ... ... ...",
    0x2018: "... ..# .#. ... ... ... ... ...",
    0x2019: "... .#. #.. ... ... ... ... ...",
    0x201A: "... ... ... ... .#. #.. ... ...",
    0x201C: "... #.# #.# ... ... ... ... ...",
    0x201D: "... #.# #.# ... ... ... ... ...",
    0x201E: "... ... ... ... #.# #.# ... ...",
    0x2022: "... ... ... .#. ### .#. ... ...",
    0x2026: "... ... ... ... ... #.# ... ...",
    0x2039: "... ... ..# .#. ..# ... ... ...",
    0x203A: "... ... #.. .#. #.. ... ... ...",
    0x20AC: "... .## ### #.. ### .## ... ...",
}

out = []
out.append("/* ---- Beyond ASCII (rat/charset.h's characters) ---------------------------\n"
           " *\n"
           " * An accented letter is its base letter with a mark on row 0 (row 1 stays\n"
           " * empty, between the mark and a small letter; a tall one -- b d h k l t --\n"
           " * keeps its row 1); a capital is squeezed into rows 2-5 first, by dropping\n"
           " * a row that repeats its neighbour. A cedilla or ogonek goes on rows 6-7.\n"
           " * The few letters that are not a letter plus a mark (sharp s, ae, l with a\n"
           " * stroke...) and the symbols are drawn as they are. Written by\n"
           " * tools/mkfont/font4x8_unicode.py from Unicode's decompositions; the\n"
           " * drawn ones are in that script: edit them there. */\n")
out.append("enum { " + ", ".join("F4_" + m for m in MARKS) + " };\n")
out.append("""
/* A mark above a letter: one row (row 0), and row 1 left empty, so the mark
   never runs into the letter's top (a diaeresis on a U would look like a
   taller U). One row of 3 pixels keeps the marks LeptOS's layouts type
   apart: acute ..#, double acute .##, grave #.., circumflex .#.,
   diaeresis #.#. Below a letter (cedilla, ogonek): rows 6 and 7. */
static const char font4x8_mark1[][4] = {
    "...",  /* none */
    "..#",  /* acute */
    "#..",  /* grave */
    ".#.",  /* circumflex */
    "##.",  /* tilde */
    "#.#",  /* diaeresis */
    ".#.",  /* ring */
    "###",  /* macron */
    "#.#",  /* breve */
    ".#.",  /* dot */
    ".#.",  /* caron */
    ".##",  /* double acute */
};
static const char font4x8_below[2][2][4] = {
    { ".#.", "##." },   /* cedilla */
    { "..#", ".##" },   /* ogonek */
};

struct font4x8_composed { uint16_t cp; char base; uint8_t mark; };
static const struct font4x8_composed font4x8_composed[] = {
""")
line = "   "
for cp, b, m in composed:
    item = " { 0x%03X, '%s', F4_%s }," % (cp, b, m)
    if len(line) + len(item) > 96:
        out.append(line + "\n")
        line = "   "
    line += item
out.append(line + "\n};\n")
out.append("""
struct font4x8_drawn { uint16_t cp; struct font4x8_glyph g; };
static const struct font4x8_drawn font4x8_drawn[] = {
""")
for cp in sorted(EXTRA):
    rows = EXTRA[cp].split()
    assert len(rows) == 8 and all(len(r) == 3 for r in rows), hex(cp)
    out.append("    { 0x%04X, { { %s } } },  /* %s */\n" % (cp, ", ".join('"%s"' % r for r in rows),
               unicodedata.name(chr(cp), "?").lower()))
out.append("};\n")
gen = "".join(out)

s = open(P, encoding='utf-8').read()
start = "/* ---- Beyond ASCII"
if start in s:                       # regenerate in place
    a = s.index(start)
    b = s.index("/* For characters the font does not have")
    s = s[:a] + gen + "\n" + s[b:]
else:
    b = s.index("/* For characters the font does not have")
    s = s[:b] + gen + "\n" + s[b:]
open(P, 'w', encoding='utf-8', newline='').write(s)
print(len(composed), "composed,", len(EXTRA), "drawn")
missing = [hex(c) for c in list(range(0xA0, 0x180)) if c not in EXTRA and c not in [x[0] for x in composed]]
print("not covered:", missing)
