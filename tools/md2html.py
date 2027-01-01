#!/usr/bin/env python3
"""md2html - the Markdown of LeptOS's documents as HTML, for the devkit.

    md2html.py <root> <file.md>...

Writes <file>.html beside each <file>.md. Only the Markdown our documents
use: headings, paragraphs, lists (one level), fenced and indented code,
tables, block quotes, **bold**, *italic*, `code` and [links](url). A code
span naming another document of the set (`docs/manifest.md`, or just
`manifest.md`) becomes a link to its HTML, found under <root>. Plain
Python 3, no packages.
"""
import html
import os
import re
import sys

STYLE = """
body { font: 16px/1.5 system-ui, sans-serif; max-width: 52em; margin: 2em auto; padding: 0 1em;
       color: #1d2330; background: #fbfbf8; }
h1, h2, h3 { line-height: 1.2; margin-top: 1.6em; }
h1 { border-bottom: 2px solid #d8a43a; padding-bottom: .2em; }
code { font: 14px/1.4 ui-monospace, monospace; background: #eef0f3; padding: 0 .25em; border-radius: 3px; }
pre { background: #1e2430; color: #e8eaee; padding: .8em 1em; overflow-x: auto; border-radius: 4px; }
pre code { background: none; color: inherit; padding: 0; }
table { border-collapse: collapse; margin: 1em 0; }
th, td { border: 1px solid #cfd4dc; padding: .3em .6em; text-align: left; vertical-align: top; }
th { background: #eef0f3; }
blockquote { border-left: 4px solid #cfd4dc; margin-left: 0; padding-left: 1em; color: #4a5160; }
a { color: #2a5d9b; }
nav { font-size: 14px; color: #6a7180; }
"""


class Doc:
    def __init__(self, root, path, known):
        self.root = root
        self.dir = os.path.dirname(os.path.abspath(path))
        self.known = known          # base name -> absolute .md path

    def link_for(self, name):
        """The relative .html for a document named in a code span, or None."""
        if not name.endswith(".md"):
            return None
        target = self.known.get(os.path.basename(name))
        if not target:
            return None
        return os.path.relpath(target[:-3] + ".html", self.dir).replace(os.sep, "/")

    def inline(self, text):
        out = []
        # Code spans first: nothing inside them is Markdown.
        for i, part in enumerate(re.split(r"(`[^`]+`)", text)):
            if i % 2:
                code = part[1:-1]
                esc = "<code>%s</code>" % html.escape(code)
                href = self.link_for(code)
                out.append('<a href="%s">%s</a>' % (href, esc) if href else esc)
                continue
            s = html.escape(part, quote=False)
            s = re.sub(r"\[([^\]]+)\]\(([^)\s]+)\)",
                       lambda m: '<a href="%s">%s</a>' % (re.sub(r"\.md$", ".html", m.group(2)), m.group(1)), s)
            s = re.sub(r"\*\*(.+?)\*\*", r"<strong>\1</strong>", s)
            s = re.sub(r"(?<![\w*])\*(?!\s)(.+?)(?<!\s)\*(?![\w*])", r"<em>\1</em>", s)
            out.append(s)
        return "".join(out)

    def convert(self, text):
        lines = text.split("\n")
        out, para, title = [], [], None
        i = 0

        def flush():
            if para:
                out.append("<p>%s</p>" % self.inline(" ".join(para)))
                para.clear()

        while i < len(lines):
            line = lines[i]
            stripped = line.strip()
            if stripped.startswith("```"):
                flush()
                i += 1
                code = []
                while i < len(lines) and not lines[i].strip().startswith("```"):
                    code.append(lines[i])
                    i += 1
                out.append("<pre><code>%s</code></pre>" % html.escape("\n".join(code)))
                i += 1
                continue
            if line.startswith("    ") and not para and stripped:
                code = []
                while i < len(lines) and (lines[i].startswith("    ") or not lines[i].strip()):
                    code.append(lines[i][4:])
                    i += 1
                while code and not code[-1].strip():
                    code.pop()
                out.append("<pre><code>%s</code></pre>" % html.escape("\n".join(code)))
                continue
            m = re.match(r"(#{1,6})\s+(.*)", line)
            if m:
                flush()
                level = len(m.group(1))
                if level == 1 and title is None:
                    title = m.group(2)
                anchor = re.sub(r"[^a-z0-9]+", "-", m.group(2).lower()).strip("-")
                out.append('<h%d id="%s">%s</h%d>' % (level, anchor, self.inline(m.group(2)), level))
                i += 1
                continue
            if stripped.startswith("|") and i + 1 < len(lines) and re.match(r"\s*\|[\s:|-]+\|\s*$", lines[i + 1]):
                flush()
                rows = []
                while i < len(lines) and lines[i].strip().startswith("|"):
                    rows.append(lines[i])
                    i += 1
                out.append(self.table(rows))
                continue
            if re.match(r"\s*([-*]|\d+\.)\s+", line):
                flush()
                ordered = bool(re.match(r"\s*\d+\.", line))
                items = []
                while i < len(lines) and lines[i].strip():
                    m = re.match(r"\s*([-*]|\d+\.)\s+(.*)", lines[i])
                    if m:
                        items.append(m.group(2))
                    elif items:
                        items[-1] += " " + lines[i].strip()
                    i += 1
                tag = "ol" if ordered else "ul"
                out.append("<%s>%s</%s>" % (tag, "".join("<li>%s</li>" % self.inline(t) for t in items), tag))
                continue
            if stripped.startswith(">"):
                flush()
                quote = []
                while i < len(lines) and lines[i].strip().startswith(">"):
                    quote.append(lines[i].strip()[1:].strip())
                    i += 1
                out.append("<blockquote><p>%s</p></blockquote>" % self.inline(" ".join(quote)))
                continue
            if not stripped:
                flush()
            else:
                para.append(stripped)
            i += 1
        flush()
        return title, "\n".join(out)

    def table(self, rows):
        def cells(row):
            row = row.strip()
            # Split on | that is not inside a code span and not escaped (\|).
            parts, cur, code = [], "", False
            j = 1
            while j < len(row) - 1:
                c = row[j]
                if c == "\\" and j + 1 < len(row) and row[j + 1] == "|":
                    cur += "|"
                    j += 2
                    continue
                if c == "`":
                    code = not code
                if c == "|" and not code:
                    parts.append(cur.strip())
                    cur = ""
                else:
                    cur += c
                j += 1
            parts.append(cur.strip())
            return parts
        head = cells(rows[0])
        h = "<tr>%s</tr>" % "".join("<th>%s</th>" % self.inline(c) for c in head)
        body = "".join("<tr>%s</tr>" % "".join("<td>%s</td>" % self.inline(c) for c in cells(r)) for r in rows[2:])
        return "<table><thead>%s</thead><tbody>%s</tbody></table>" % (h, body)


def main():
    if len(sys.argv) < 3:
        sys.exit("usage: md2html.py <root> <file.md>...")
    root = os.path.abspath(sys.argv[1])
    files = sys.argv[2:]
    known = {os.path.basename(f): os.path.abspath(f) for f in files}
    readme = os.path.join(root, "README.html")
    for f in files:
        doc = Doc(root, f, known)
        with open(f, encoding="utf-8") as fh:
            title, body = doc.convert(fh.read())
        title = title or os.path.basename(f)[:-3]
        home = os.path.relpath(readme, doc.dir).replace(os.sep, "/")
        nav = '<nav><a href="%s">LeptOS devkit</a></nav>' % home if os.path.abspath(f) != os.path.join(root, "README.md") else ""
        with open(f[:-3] + ".html", "w", encoding="utf-8", newline="\n") as fh:
            fh.write('<!DOCTYPE html>\n<html lang="en">\n<head>\n<meta charset="utf-8">\n'
                     '<meta name="viewport" content="width=device-width, initial-scale=1">\n'
                     "<title>%s</title>\n<style>%s</style>\n</head>\n<body>\n%s\n%s\n</body>\n</html>\n"
                     % (html.escape(title), STYLE, nav, body))


if __name__ == "__main__":
    main()
