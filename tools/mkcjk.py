#!/usr/bin/env python3
"""mkcjk.py - src/user/lib/mail/cjk.c: the two-byte character sets of older
mail (Japanese, Chinese, Korean) as Unicode, from Python's codecs, which
follow unicode.org's mapping files.   python3 tools/mkcjk.py > .../cjk.c"""
import sys

def char(raw, codec):
    try:
        s = raw.decode(codec)
    except UnicodeDecodeError:
        return 0
    return ord(s) if len(s) == 1 and ord(s) < 0x10000 else 0

TABLES = [
    ('cjk_jis', 94, 94, 'JIS X 0208 (cp932\'s): rows and cells from 0', lambda r, c: char(bytes([r + 0xA1, c + 0xA1]), 'euc_jp') or sjis(r, c)),
    ('cjk_gbk', 126, 191, 'GBK: bytes from 81 and 40', lambda r, c: char(bytes([r + 0x81, c + 0x40]), 'gbk')),
    ('cjk_big5', 126, 191, 'Big5 (cp950): bytes from 81 and 40', lambda r, c: char(bytes([r + 0x81, c + 0x40]), 'cp950')),
    ('cjk_korean', 126, 191, 'EUC-KR (cp949): bytes from 81 and 40', lambda r, c: char(bytes([r + 0x81, c + 0x40]), 'cp949')),
]
def sjis(r, c):
    a, b = r // 2, c + (94 if r % 2 else 0)
    return char(bytes([a + (0x81 if a < 31 else 0xC1), b + (0x40 if b < 63 else 0x41)]), 'cp932')

out = sys.stdout.reconfigure(encoding='ascii', newline='\n') or sys.stdout
out.write('/* cjk.c - two-byte character sets as Unicode (0: none). Made by tools/mkcjk.py\n'
          '   from Python\'s codecs, which follow unicode.org\'s mapping files. */\n#include "mail_in.h"\n')
for name, rows, cells, what, f in TABLES:
    v = [f(r, c) for r in range(rows) for c in range(cells)]
    out.write('\n/* %s. */\nconst unsigned short %s[%d][%d] = {\n' % (what, name, rows, cells))
    for r in range(rows):
        row = v[r * cells:(r + 1) * cells]
        while row and not row[-1]: row.pop()
        out.write('{%s},\n' % ','.join('%d' % x for x in row or [0]))
    out.write('};\n')
