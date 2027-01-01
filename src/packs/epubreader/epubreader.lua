-- reader.lua - a small EPUB reader for LeptOS. Pure Lua on the gfx + zip
-- C modules (see apps/lua/luagfx.c, luazip.c). It opens an .epub, lays out
-- each chapter's XHTML into wrapped, paginated pages, and renders them with
-- real serif fonts (regular/bold/italic) plus headings, lists and quotes.
--
--   lua reader.lua [book.epub]
--
-- Menus (mouse or keyboard): File (Open, Quit) and Bookmarks (add, jump, delete).
-- Bookmarks are labelled and remembered per book under $LOCALAPPDATA/epubreader;
-- each book also auto-resumes where you left off.
-- Text is UTF-8. Long words are hyphenated (Knuth-Liang, hyph-utf8 patterns)
-- in the chapter's language: English, Hungarian or German; Settings can turn
-- it off. Soft hyphens in the book are always honoured.
--
-- Keys: Space / Right / PageDown = next page, Left / PageUp = previous,
--       Home / End = first / last page, n / p = next / previous chapter,
--       o = open a book, b = add bookmark, m = Bookmarks menu, f = File menu,
--       + / - = text size, q / Esc = quit.
-- Mouse: click the menu bar to open a menu; in the page, click the right third
--        = next page, the left third = previous.

local gfx = require "gfx"
local zip = require "zip"
local sys = require "sys"
-- Its words in the user's language (sys 1.2; catalogs in the pack's locale/).
-- `__` is the throwaway name, so `_` is always this.
local _, ngettext = sys.gettext("epubreader")

------------------------------------------------------------------ appearance
local FONT = "/usr/share/font/"
local F_MONO = FONT .. "DejaVuSansMono.ttf"   -- inline <code> face: always monospace

-- Selectable body font families. Only Serif ships bold/italic files; Sans and
-- Mono reuse their regular file for every style (headings still differ by size).
local FAMILIES = {
    { id = "serif", name = "Serif",
      reg  = FONT .. "DejaVuSerif.ttf",         bold = FONT .. "DejaVuSerif-Bold.ttf",
      ital = FONT .. "DejaVuSerif-Italic.ttf",  bi   = FONT .. "DejaVuSerif-BoldItalic.ttf" },
    { id = "sans", name = "Sans",
      reg  = FONT .. "DejaVuSans.ttf", bold = FONT .. "DejaVuSans.ttf",
      ital = FONT .. "DejaVuSans.ttf", bi   = FONT .. "DejaVuSans.ttf" },
    { id = "mono", name = "Mono",
      reg  = FONT .. "DejaVuSansMono.ttf", bold = FONT .. "DejaVuSansMono.ttf",
      ital = FONT .. "DejaVuSansMono.ttf", bi   = FONT .. "DejaVuSansMono.ttf" },
}
-- The chosen body font is a source path; it is picked with the system font
-- dialog. A path matching a known FAMILIES regular gets that family's bold/
-- italic faces; any other font is used single-face (reused for every style).
local function font_name(p) return (p:match("([^/]+)$") or p):gsub("%.%w+$", "") end
local font_path = FAMILIES[1].reg
local function cur_family()
    for __, fam in ipairs(FAMILIES) do
        if fam.reg == font_path then return fam end
    end
    return { name = font_name(font_path),
             reg = font_path, bold = font_path, ital = font_path, bi = font_path }
end

local WIN_W, WIN_H = 560, 720
local MARGIN   = 26
local FOOTER_H = 22
local LINEGAP  = 4

local C_BG    = 0xFBF7EE          -- warm paper (page background; user-settable)
local C_TEXT  = 0x201A14          -- body text (user-settable)
local C_DIM   = 0x8A8375
local C_RULE  = 0xCFC7B5
local C_QUOTE = 0x5F5848

local C_MARK       = 0xD00000     -- bookmark dashed line + label chip bg (user-settable)
local C_MARK_LABEL = 0xFFFFFF     -- bookmark label text (user-settable)

local MENU_H  = 26
local C_BAR   = 0xECE6D8          -- menu bar
local C_HI    = 0x3A74C0          -- selection highlight
local C_PANEL = 0xFFFFFF          -- dialog / sidebar surface (theme-driven)
local C_FIND  = 0xFFE27A          -- search-hit highlight behind the text (theme-driven)
local C_FIND_CUR = 0xFFA94D       -- the current hit, drawn stronger (theme-driven)

-- Day / night palettes. Toggling a theme reassigns the whole set; the per-colour
-- settings pickers then override page bg / text / bookmark on top of it.
local THEMES = {
    day   = { bg = 0xFBF7EE, text = 0x201A14, dim = 0x8A8375, rule = 0xCFC7B5, quote = 0x5F5848,
              bar = 0xECE6D8, hi = 0x3A74C0, panel = 0xFFFFFF, mark = 0xD00000, mark_label = 0xFFFFFF,
              find = 0xFFE27A, find_cur = 0xFFA94D },
    night = { bg = 0x1C1B19, text = 0xD9D2C5, dim = 0x8F897B, rule = 0x3A3833, quote = 0xB7AE9C,
              bar = 0x262420, hi = 0x3A74C0, panel = 0x2A2824, mark = 0xE0473C, mark_label = 0xFFFFFF,
              find = 0x7A6420, find_cur = 0xB0661A },
}
local current_theme = "day"
local function apply_theme_palette(name)
    local t = THEMES[name]; if not t then return end
    current_theme = name
    C_BG, C_TEXT, C_DIM, C_RULE, C_QUOTE = t.bg, t.text, t.dim, t.rule, t.quote
    C_BAR, C_HI, C_PANEL = t.bar, t.hi, t.panel
    C_MARK, C_MARK_LABEL, C_FIND, C_FIND_CUR = t.mark, t.mark_label, t.find, t.find_cur
end

local content_w   = WIN_W - 2 * MARGIN
local content_top  = MENU_H + 8
local content_h   = WIN_H - content_top - FOOTER_H - 10

------------------------------------------------------------------ UTF-8
-- Book text is UTF-8. The fonts carry ASCII, Latin-1, Latin Extended-A and a
-- few typographic marks (rat/charset.h); anything else draws as '?'.

-- The codepoint at byte i of s and the length of its sequence (a stray byte
-- counts as one character of its own value).
local function utf8_at(s, i)
    local b = string.byte(s, i)
    if b < 0x80 then return b, 1 end
    local n = b >= 0xF0 and 4 or b >= 0xE0 and 3 or b >= 0xC0 and 2 or 1
    if n == 1 or i + n - 1 > #s then return b, 1 end
    local cp = b & (0x7F >> n)
    for k = 1, n - 1 do
        local c = string.byte(s, i + k)
        if c < 0x80 or c > 0xBF then return b, 1 end
        cp = (cp << 6) | (c & 0x3F)
    end
    return cp, n
end

-- Byte offset of the start of the character before byte i (i > 1).
local function utf8_back(s, i)
    i = i - 1
    while i > 1 do
        local b = string.byte(s, i)
        if b < 0x80 or b >= 0xC0 then break end
        i = i - 1
    end
    return i
end

-- Every codepoint the fonts carry, for the advance tables.
local CHARSET = {}
for c = 32, 126 do CHARSET[#CHARSET + 1] = c end
for c = 0xA0, 0x17F do CHARSET[#CHARSET + 1] = c end
for __, c in ipairs({ 0x2C6, 0x2C7, 0x2D8, 0x2D9, 0x2DA, 0x2DB, 0x2DC, 0x2DD,
                     0x2013, 0x2014, 0x2018, 0x2019, 0x201A, 0x201C, 0x201D, 0x201E,
                     0x2022, 0x2026, 0x2039, 0x203A, 0x20AC, 0x2122, 0xFFFD }) do
    CHARSET[#CHARSET + 1] = c
end

-- Lower case for searching: ASCII, Latin-1 and Latin Extended-A. Each pair has
-- the same UTF-8 length, so byte positions in the lowered text still match
-- the text on the page.
local LOWER = {}
for c = 0xC0, 0xDE do
    if c ~= 0xD7 then LOWER[utf8.char(c)] = utf8.char(c + 0x20) end
end
local function pairs_from(first, last)        -- upper at first, first+2, ...
    for c = first, last, 2 do LOWER[utf8.char(c)] = utf8.char(c + 1) end
end
pairs_from(0x100, 0x12E); pairs_from(0x132, 0x136); pairs_from(0x139, 0x147)
pairs_from(0x14A, 0x176); pairs_from(0x179, 0x17D)
LOWER[utf8.char(0x178)] = utf8.char(0xFF)

local function lower(s)
    return (s:lower():gsub("[\xC3-\xC5][\x80-\xBF]", LOWER))
end

------------------------------------------------------------------ fonts
local base_size = 18
local faces = {}

local function load_faces(sz)
    local function f(path, px, mono)
        local fo, h = gfx.loadfont(path, px, mono or 0)
        if not fo then return nil end
        return { font = fo, h = h, adv = nil }
    end
    local fam = cur_family()
    faces = {}
    faces.reg  = f(fam.reg,  sz)
    faces.bold = f(fam.bold, sz)
    faces.ital = f(fam.ital, sz)
    faces.bi   = f(fam.bi,   sz)
    faces.mono = f(F_MONO, sz)
    faces.h1   = f(fam.bold, math.floor(sz * 1.7))
    faces.h2   = f(fam.bold, math.floor(sz * 1.45))
    faces.h3   = f(fam.bold, math.floor(sz * 1.2))
    if not faces.reg then                       -- the chosen font is gone: another
        for __, other in ipairs(FAMILIES) do
            if other.reg ~= font_path then
                faces.reg = f(other.reg, sz)
                if faces.reg then break end
            end
        end
        assert(faces.reg, _("No font could be opened."))
    end
    for __, k in ipairs({ "bold", "ital", "bi", "mono", "h1", "h2", "h3" }) do
        faces[k] = faces[k] or faces.reg
    end
end

-- Build a per-face advance table (by codepoint, every character the fonts
-- carry) so word widths are a cheap sum.
local function build_adv(w)
    for __, fc in pairs(faces) do
        if fc and not fc.adv then
            w:setfont(fc.font)
            local adv = {}
            for __, c in ipairs(CHARSET) do adv[c] = w:textwidth(utf8.char(c), 1) end
            fc.adv = adv
            fc.sp = adv[32]
            fc.q  = adv[63]
        end
    end
end

local function word_w(fc, s)
    local adv, q, tot = fc.adv, fc.q, 0
    local i, n = 1, #s
    while i <= n do
        local b = string.byte(s, i)
        if b < 0x80 then
            tot = tot + (adv[b] or q)
            i = i + 1
        else
            local cp, len = utf8_at(s, i)
            tot = tot + (adv[cp] or q)
            i = i + len
        end
    end
    return tot
end

local function face_for(kind, style)
    if kind == "h1" then return faces.h1, C_TEXT end
    if kind == "h2" then return faces.h2, C_TEXT end
    if kind == "h3" then return faces.h3, C_TEXT end
    if kind == "h4" or kind == "h5" or kind == "h6" then return faces.bold, C_TEXT end
    if kind == "pre" then return faces.mono, C_TEXT end
    local col = (kind == "quote") and C_QUOTE or C_TEXT
    if style == "bold" then return faces.bold, col end
    if style == "ital" then return faces.ital, col end
    if style == "bi"   then return faces.bi,   col end
    if style == "mono" then return faces.mono, col end
    return faces.reg, col
end

------------------------------------------------------------------ entities
-- Named entities: XML's five, all of Latin-1 (in codepoint order from U+00A0)
-- and the typographic ones the fonts carry.
local named = { lt = "<", gt = ">", amp = "&", quot = '"', apos = "'" }
do
    local latin1 = {
        "nbsp", "iexcl", "cent", "pound", "curren", "yen", "brvbar", "sect",
        "uml", "copy", "ordf", "laquo", "not", "shy", "reg", "macr",
        "deg", "plusmn", "sup2", "sup3", "acute", "micro", "para", "middot",
        "cedil", "sup1", "ordm", "raquo", "frac14", "frac12", "frac34", "iquest",
        "Agrave", "Aacute", "Acirc", "Atilde", "Auml", "Aring", "AElig", "Ccedil",
        "Egrave", "Eacute", "Ecirc", "Euml", "Igrave", "Iacute", "Icirc", "Iuml",
        "ETH", "Ntilde", "Ograve", "Oacute", "Ocirc", "Otilde", "Ouml", "times",
        "Oslash", "Ugrave", "Uacute", "Ucirc", "Uuml", "Yacute", "THORN", "szlig",
        "agrave", "aacute", "acirc", "atilde", "auml", "aring", "aelig", "ccedil",
        "egrave", "eacute", "ecirc", "euml", "igrave", "iacute", "icirc", "iuml",
        "eth", "ntilde", "ograve", "oacute", "ocirc", "otilde", "ouml", "divide",
        "oslash", "ugrave", "uacute", "ucirc", "uuml", "yacute", "thorn", "yuml",
    }
    for k, name in ipairs(latin1) do named[name] = utf8.char(0x9F + k) end
    for name, c in pairs({ OElig = 0x152, oelig = 0x153, Scaron = 0x160, scaron = 0x161,
                           Yuml = 0x178, circ = 0x2C6, tilde = 0x2DC,
                           ndash = 0x2013, mdash = 0x2014, lsquo = 0x2018, rsquo = 0x2019,
                           sbquo = 0x201A, ldquo = 0x201C, rdquo = 0x201D, bdquo = 0x201E,
                           bull = 0x2022, hellip = 0x2026, lsaquo = 0x2039, rsaquo = 0x203A,
                           euro = 0x20AC, trade = 0x2122 }) do
        named[name] = utf8.char(c)
    end
end
local function num_ent(n)
    if not n or n <= 0 or n > 0x10FFFF or (n >= 0xD800 and n <= 0xDFFF) then return "" end
    return utf8.char(n)
end
-- Soft hyphens (U+00AD) are never shown. Chapter text keeps them (keep_shy):
-- the layout may break a word there; everywhere else they are dropped.
local SHY = utf8.char(0xAD)
local function unescape(s, keep_shy)
    s = s:gsub("&#[xX](%x+);", function(h) return num_ent(tonumber(h, 16)) end)
    s = s:gsub("&#(%d+);",  function(d) return num_ent(tonumber(d)) end)
    s = s:gsub("&(%a+);",   function(n) return named[n] or "" end)
    if not keep_shy then s = s:gsub(SHY, "") end
    return s
end

------------------------------------------------------------------ hyphenation
-- Knuth-Liang hyphenation with the TeX patterns of hyph-utf8 (shipped in the
-- pack's hyph/ directory). A pattern like "1ba" or "a2b1c" holds letters with
-- digits between them; every pattern found inside ".word." raises the digits
-- at its gaps, and an odd digit at a gap means the word may break there.
local HYPH_DIR = ((arg and arg[0] or ""):match("^(.*)/") or ".") .. "/hyph/"
local HYPH = {                  -- by language tag: patterns, exceptions, hyphenmins
    en = { file = "hyph-en-us", left = 2, right = 3, exceptions = true },
    hu = { file = "hyph-hu",    left = 2, right = 2 },
    de = { file = "hyph-de-1996", left = 2, right = 2 },
}
local hyphenate = true          -- the Settings switch
local hyph_lang                 -- the HYPH entry for the chapter being laid out

-- The patterns of one language: { pat = {letters -> digit string}, max = longest
-- pattern in characters, exc = {word -> {break gaps}} }. Read on first use.
local function hyph_load(h)
    if h.pat or h.failed then return h end
    local fh = io.open(HYPH_DIR .. h.file .. ".pat.txt", "r")
    if not fh then h.failed = true; return h end
    local pat, max = {}, 0
    local digits, letters = {}, {}
    for line in fh:lines() do
        local nd, nl = 0, 0
        local pending = "0"
        for ch in line:gmatch(utf8.charpattern) do
            if ch >= "0" and ch <= "9" then
                pending = ch
            elseif ch ~= " " and ch ~= "\r" then
                nd = nd + 1; digits[nd] = pending; pending = "0"
                nl = nl + 1; letters[nl] = ch
            end
        end
        if nl > 0 then
            nd = nd + 1; digits[nd] = pending
            pat[table.concat(letters, "", 1, nl)] = table.concat(digits, "", 1, nd)
            if nl > max then max = nl end
        end
    end
    fh:close()
    h.pat, h.max = pat, max
    h.exc = {}
    if h.exceptions then
        local ef = io.open(HYPH_DIR .. h.file .. ".hyp.txt", "r")
        if ef then
            for line in ef:lines() do
                local word = line:gsub("%s", "")
                local gaps, n = {}, 0
                for ch in word:gmatch(utf8.charpattern) do
                    if ch == "-" then gaps[n] = true else n = n + 1 end
                end
                if n > 0 then h.exc[(word:gsub("-", ""))] = gaps end
            end
            ef:close()
        end
    end
    return h
end

-- The hyphenation entry for a language tag ("en-GB", "hu", "de-AT"), or nil.
local function hyph_for(tag)
    if not tag then return nil end
    return HYPH[(tag:lower():match("^(%a%a)")) or ""]
end

-- Letters (by our charset: ASCII letters and Latin-1/Ext-A letters) a word
-- core is made of; anything else ends it.
local function is_letter(cp)
    return (cp >= 0x41 and cp <= 0x5A) or (cp >= 0x61 and cp <= 0x7A) or
           (cp >= 0xC0 and cp <= 0x17F and cp ~= 0xD7 and cp ~= 0xF7)
end

-- Break gaps of a plain lower-case word given as an array of characters:
-- gaps[k] = true means it may break after character k.
local function hyph_gaps(h, chars)
    local n = #chars
    local gaps = {}
    if n < h.left + h.right then return gaps end
    local key = table.concat(chars)
    local exc = h.exc[key]
    if exc then
        for k in pairs(exc) do
            if k >= h.left and n - k >= h.right then gaps[k] = true end
        end
        return gaps
    end
    -- w = "." chars "."; value[g] is the digit at the gap before w[g].
    local w = { "." }
    for i = 1, n do w[i + 1] = chars[i] end
    w[n + 2] = "."
    local value = {}
    local pat, max = h.pat, h.max
    for i = 1, n + 2 do
        for j = i, math.min(n + 2, i + max - 1) do
            local d = pat[table.concat(w, "", i, j)]
            if d then
                for k = 1, #d do
                    local v = string.byte(d, k) - 48
                    local g = i + k - 1
                    if v > (value[g] or 0) then value[g] = v end
                end
            end
        end
    end
    -- The gap before w[g] is after word character g - 2.
    for k = h.left, n - h.right do
        if (value[k + 2] or 0) % 2 == 1 then gaps[k] = true end
    end
    return gaps
end

-- Places a word (as it is in the text: it may hold soft hyphens) may break:
-- a list of { head = text for this line, tail = rest of the word }, the head
-- ending in a hyphen. Soft hyphens, if the word has any, decide alone;
-- otherwise the hyphens already in it and the patterns of the language.
local function break_points(word)
    local out = {}
    local function strip(t) return (t:gsub(SHY, "")) end
    if word:find(SHY, 1, true) then
        local p = 1
        while true do
            local a = word:find(SHY, p, true)
            if not a then break end
            local head, tail = strip(word:sub(1, a - 1)), strip(word:sub(a + #SHY))
            if head ~= "" and tail ~= "" then out[#out + 1] = { head = head .. "-", tail = tail, added = true } end
            p = a + #SHY
        end
        return out
    end
    -- Hyphens already in the word ("számítógép-felhasználók"): break after them.
    local p = 1
    while true do
        local a = word:find("-", p, true)
        if not a then break end
        if a > 1 and a < #word then
            out[#out + 1] = { head = word:sub(1, a), tail = word:sub(a + 1), added = false }
        end
        p = a + 1
    end
    local h = hyphenate and hyph_lang and hyph_load(hyph_lang)
    if not h or not h.pat then return out end
    -- Each run of letters is hyphenated on its own (punctuation around and
    -- inside a word stays where it is).
    local i, n = 1, #word
    while i <= n do
        local cp, len = utf8_at(word, i)
        if is_letter(cp) then
            local start, chars, offs = i, {}, {}
            while i <= n do
                cp, len = utf8_at(word, i)
                if not is_letter(cp) then break end
                chars[#chars + 1] = lower(word:sub(i, i + len - 1))
                offs[#chars] = i + len           -- byte after this character
                i = i + len
            end
            for k in pairs(hyph_gaps(h, chars)) do
                out[#out + 1] = { head = word:sub(1, offs[k] - 1) .. "-", tail = word:sub(offs[k]), added = true }
            end
        else
            i = i + len
        end
    end
    return out
end

------------------------------------------------------------------ book model
local book = { arc = nil, title = "", author = "", spine = {}, toc = {} }

local function basename(p) return p:match("([^/]+)$") or "" end

-- The two parts of an href as it stands in a book's files: the path and the
-- anchor behind '#' (or nil), without XML's and the URL's escapes.
local function split_href(href)
    local function plain(s)
        return (s:gsub("%%(%x%x)", function(h) return string.char(tonumber(h, 16)) end))
    end
    href = unescape(href)
    local frag = href:match("#(.+)$")
    return plain((href:gsub("[#?].*$", ""))), frag and plain(frag)
end

-- The file in the archive an href means that was found in `dir` (ending in
-- "/", or ""): "." and ".." followed, escapes undone. Some books escape the
-- names in the archive too: then that one. Also the anchor.
local function resolve_path(arc, dir, href)
    local function norm(p)
        local parts = {}
        for seg in p:gmatch("[^/]+") do
            if seg == ".." then parts[#parts] = nil
            elseif seg ~= "." then parts[#parts + 1] = seg end
        end
        return table.concat(parts, "/")
    end
    local path, frag = split_href(href)
    local found = norm((path:sub(1, 1) == "/" and "" or dir) .. path)
    if arc and not arc:exists(found) then
        local raw = norm(dir .. (href:gsub("[#?].*$", "")))
        if arc:exists(raw) then found = raw end
    end
    return found, frag
end

-- Build a table of contents: a list of { title=, chap=<spine index>,
-- frag=<anchor id or nil>, depth=<0 for a chapter, 1 for its sections, ...> }.
-- Prefers the EPUB3 nav document, then the EPUB2 .ncx, then generated chapter
-- names. TOC hrefs are matched to spine entries by filename (unique within an
-- epub); the part after '#' names an anchor inside the chapter.
local function load_toc(a, pkg, opfdir, spine)
    local byfile, byname = {}, {}
    for i, e in ipairs(spine) do
        if e.html then
            byfile[e.html] = byfile[e.html] or i
            byname[basename(e.html)] = byname[basename(e.html)] or i
        end
    end
    local tocdir = opfdir               -- of the file being read: its hrefs start there
    local toc = {}
    local function add(title, href, depth)
        local file, frag = "", nil
        if href then file, frag = resolve_path(a, tocdir, href) end
        local i = href and (byfile[file] or byname[basename(file)])
        title = unescape((title or ""):gsub("<.->", "")):gsub("%s+", " ")
        title = title:gsub("^%s+", ""):gsub("%s+$", "")
        if i and title ~= "" then
            toc[#toc + 1] = { title = title, chap = i, frag = frag, depth = math.max(0, depth or 0) }
        end
    end

    -- EPUB3: the manifest item flagged properties="nav".
    local navhref
    for item in pkg:gmatch("<item%s(.-)/?>") do
        local href  = item:match('href%s*=%s*"(.-)"')
        local props = item:match('properties%s*=%s*"(.-)"')
        if href and props and props:find("nav", 1, true) then navhref = href; break end
    end
    if navhref then
        local navpath = resolve_path(a, opfdir, navhref)
        local nav = a:read(navpath)
        tocdir = navpath:match("^(.*/)") or ""
        if nav then
            -- Walk the tags in order: each <ol> nests one level deeper, and an
            -- <a> takes the depth of the lists around it.
            local block = nav:match("<nav[^>]-toc.-</nav>") or nav
            local depth = 0
            for at, close, name, attrs, after in block:gmatch("()<(/?)(%a+)([^>]*)>()") do
                name = name:lower()
                if name == "ol" then
                    depth = depth + (close == "/" and -1 or 1)
                elseif name == "a" and close == "" then
                    local href = attrs:match('href%s*=%s*"(.-)"')
                    local stop = block:find("</a>", after, true)
                    if href and stop then add(block:sub(after, stop - 1), href, depth - 1) end
                end
            end
        end
    end

    -- EPUB2 fallback: the .ncx (spine toc="id", or a dtbncx manifest item).
    if #toc == 0 then
        local ncxid = pkg:match('<spine[^>]-toc%s*=%s*"(.-)"')
        local ncxhref
        if ncxid then
            for item in pkg:gmatch("<item%s(.-)/?>") do
                if (" " .. item):match('%sid%s*=%s*"(.-)"') == ncxid then
                    ncxhref = item:match('href%s*=%s*"(.-)"')
                    break
                end
            end
        end
        if not ncxhref then
            for item in pkg:gmatch("<item%s(.-)/?>") do
                if item:find("dtbncx", 1, true) then ncxhref = item:match('href%s*=%s*"(.-)"'); break end
            end
        end
        if ncxhref then
            local ncxpath = resolve_path(a, opfdir, ncxhref)
            local ncx = a:read(ncxpath)
            tocdir = ncxpath:match("^(.*/)") or ""
            if ncx then
                -- navPoints nest: walk the tags, counting the open ones.
                local depth, label = 0, nil
                for close, name, attrs, after in ncx:gmatch("<(/?)([%a:]+)([^>]*)>()") do
                    if name == "navPoint" then
                        depth = depth + (close == "/" and -1 or 1)
                        label = nil
                    elseif name == "text" and close == "" then
                        local stop = ncx:find("</text>", after, true)
                        label = label or (stop and ncx:sub(after, stop - 1))
                    elseif name == "content" and close == "" then
                        add(label, attrs:match('src%s*=%s*"(.-)"'), depth - 1)
                    end
                end
            end
        end
    end

    -- Last resort: one entry per spine chapter.
    if #toc == 0 then
        local n = 0
        for i, e in ipairs(spine) do
            if e.cover then toc[#toc + 1] = { title = _("Cover"), chap = i }
            else n = n + 1; toc[#toc + 1] = { title = string.format(_("Chapter %d"), n), chap = i } end
        end
    end
    return toc
end

local function load_book(path)
    local a, err = zip.open(path)
    if not a then return nil, err end
    local container = a:read("META-INF/container.xml")
    if not container then a:close(); return nil, _("no container.xml") end
    local opf = container:match('full%-path%s*=%s*"(.-)"')
             or container:match("full%-path%s*=%s*'(.-)'")
    if not opf then a:close(); return nil, _("no OPF in container") end
    local opfdir = opf:match("^(.*/)") or ""
    local pkg = a:read(opf)
    if not pkg then a:close(); return nil, _("cannot read OPF") end

    local title  = unescape(pkg:match("<dc:title[^>]*>(.-)</dc:title>") or _("(untitled)"))
    local author = unescape(pkg:match("<dc:creator[^>]*>(.-)</dc:creator>") or "")
    local lang   = pkg:match("<dc:language[^>]*>%s*(.-)%s*</dc:language>")

    local manifest = {}
    local coverhref
    for item in pkg:gmatch("<item%s(.-)/?>") do
        local id    = item:match('id%s*=%s*"(.-)"')
        local href  = item:match('href%s*=%s*"(.-)"')
        local props = item:match('properties%s*=%s*"(.-)"')
        if id and href then manifest[id] = resolve_path(a, opfdir, href) end
        if href and props and props:find("cover%-image") then coverhref = resolve_path(a, opfdir, href) end
    end
    if not coverhref then                       -- EPUB2 <meta name="cover" content="id">
        local cid = pkg:match('<meta%s+name%s*=%s*"cover"%s+content%s*=%s*"(.-)"')
                 or pkg:match('<meta%s+content%s*=%s*"(.-)"%s+name%s*=%s*"cover"')
        if cid and manifest[cid] then coverhref = manifest[cid] end
    end

    -- Spine entries are typed: { cover = zippath } or { html = zippath }.
    local spine = {}
    if coverhref then spine[#spine + 1] = { cover = coverhref } end
    for idref in pkg:gmatch('<itemref%s+[^>]-idref%s*=%s*"(.-)"') do
        if manifest[idref] then spine[#spine + 1] = { html = manifest[idref] } end
    end
    if #spine == 0 then a:close(); return nil, _("empty spine") end

    local toc = load_toc(a, pkg, opfdir, spine)

    if book.arc then book.arc:close() end
    book = { arc = a, title = title, author = author, spine = spine, images = {}, toc = toc,
             lang = lang }
    return book
end

-- Decode an image entry once, caching the result (or false on failure) in
-- book.images. Returns { img, w, h } or false.
local function load_image(zippath)
    local c = book.images[zippath]
    if c ~= nil then return c end
    local rec = false
    if book.arc and book.arc:exists(zippath) then
        local bytes = book.arc:read(zippath)
        if bytes then
            local img, iw, ih = gfx.loadimage(bytes)
            if img then rec = { img = img, w = iw, h = ih } end
        end
    end
    book.images[zippath] = rec
    return rec
end

------------------------------------------------------------------ HTML -> blocks
-- A block = { kind, runs = {{text, style} | {br=true}}, indent, marker, bullet }
-- style is one of: reg bold ital bi mono. An image block is { kind="img", imgpath }.
local BLOCK = { p = true, div = true, h1 = "h1", h2 = "h2", h3 = "h3",
    h4 = "h4", h5 = "h5", h6 = "h6", blockquote = true, li = true, pre = true }

local function parse_chapter(html, chapterdir)
    chapterdir = chapterdir or ""
    local body = html:match("<body[^>]*>(.-)</body>") or html
    local blocks, cur = {}, nil
    local anchors = {}               -- id="..." -> the index of the block it is in
    local st = { b = 0, i = 0, mono = 0 }
    local lists = {}                 -- stack of {ordered=bool, n=number}
    local pre = 0

    local function newblock(kind, indent, marker, bullet)
        cur = { kind = kind or "p", runs = {}, indent = indent or 0,
                marker = marker, bullet = bullet }
        blocks[#blocks + 1] = cur
    end
    local function run_style()
        if st.mono > 0 then return "mono" end
        if st.b > 0 and st.i > 0 then return "bi" end
        if st.b > 0 then return "bold" end
        if st.i > 0 then return "ital" end
        return "reg"
    end
    local function addtext(txt)
        if txt == "" then return end
        if not cur then newblock("p") end
        local r = cur.runs
        r[#r + 1] = { text = txt, style = run_style() }
    end
    local function addbreak()
        if not cur then newblock("p") end
        cur.runs[#cur.runs + 1] = { br = true }
    end

    local function open(name, tag)
        if name == "br" then addbreak()
        elseif name == "hr" then newblock("hr"); cur = nil
        elseif BLOCK[name] then
            if name == "blockquote" then newblock("quote", 14)
            elseif name == "li" then
                local l = lists[#lists]
                if l and l.ordered then
                    l.n = l.n + 1; newblock("li", 30, l.n, nil)
                else
                    newblock("li", 24, nil, true)
                end
            elseif name == "pre" then pre = pre + 1; newblock("pre")
            else newblock(BLOCK[name] == true and "p" or BLOCK[name]) end
        elseif name == "ul" then lists[#lists + 1] = { ordered = false }
        elseif name == "ol" then lists[#lists + 1] = { ordered = true, n = 0 }
        elseif name == "b" or name == "strong" then st.b = st.b + 1
        elseif name == "i" or name == "em" then st.i = st.i + 1
        elseif name == "code" or name == "tt" or name == "kbd" then st.mono = st.mono + 1
        elseif name == "img" or name == "image" then
            local src = tag and (tag:match('src%s*=%s*"(.-)"')
                             or tag:match("src%s*=%s*'(.-)'")
                             or tag:match('xlink:href%s*=%s*"(.-)"')
                             or tag:match('href%s*=%s*"(.-)"'))
            if src and src ~= "" then
                newblock("img"); cur.imgpath = resolve_path(book.arc, chapterdir, src); cur = nil
            else
                addtext("[image]")
            end
        end
        -- span, a, sup, sub, etc: ignored (text flows on)
        -- An anchor is the block this tag opened, the one it sits in, or
        -- (between blocks) the next one.
        local id = tag and (tag:match('%sid%s*=%s*"(.-)"') or tag:match("%sid%s*=%s*'(.-)'")
                            or (name == "a" and tag:match('%sname%s*=%s*"(.-)"')))
        if id and not anchors[id] then
            anchors[id] = (cur or BLOCK[name]) and #blocks or #blocks + 1
        end
    end
    local function close(name)
        if name == "b" or name == "strong" then st.b = math.max(0, st.b - 1)
        elseif name == "i" or name == "em" then st.i = math.max(0, st.i - 1)
        elseif name == "code" or name == "tt" or name == "kbd" then st.mono = math.max(0, st.mono - 1)
        elseif name == "ul" or name == "ol" then lists[#lists] = nil
        elseif name == "pre" then pre = math.max(0, pre - 1); cur = nil
        elseif BLOCK[name] then cur = nil
        end
    end

    local i, n = 1, #body
    while i <= n do
        local lt = body:find("<", i, true)
        if not lt then
            addtext(unescape((body:sub(i):gsub("%s+", " ")), true))
            break
        end
        if lt > i then
            local chunk = body:sub(i, lt - 1)
            if pre > 0 then
                -- preserve newlines in <pre>: split into text + breaks
                for seg, nl in chunk:gmatch("([^\n]*)(\n?)") do
                    if seg ~= "" then addtext(unescape(seg, true)) end
                    if nl == "\n" then addbreak() end
                    if seg == "" and nl == "" then break end
                end
            else
                addtext(unescape((chunk:gsub("%s+", " ")), true))
            end
        end
        local gt = body:find(">", lt, true)
        if not gt then break end
        local tag = body:sub(lt + 1, gt - 1)
        if body:sub(lt, lt + 3) == "<!--" then
            -- comment: skip to its -->
            local e = body:find("-->", lt + 4, true)
            gt = e and (e + 2) or gt
        elseif tag:sub(1, 1) == "/" then
            close((tag:sub(2):match("^%s*(%a+)") or ""):lower())
        elseif tag:sub(1, 1) ~= "!" and tag:sub(1, 1) ~= "?" then
            open((tag:match("^%s*(%a[%w]*)") or ""):lower(), tag)
        end
        i = gt + 1
    end
    return blocks, anchors
end

------------------------------------------------------------------ layout
local function wrap_block(blk)
    local indent = blk.indent or 0
    local avail = content_w - indent
    if avail < 48 then avail = 48 end
    local SPW = faces.reg.sp
    local rows = {}
    local segs, linew, started, firstline, rowh = {}, 0, false, true, 0
    local pendsp = false

    -- brk: how the row's last word goes on: "added" (we hyphenated it),
    -- "hyphen" (after a hyphen of its own) or nil (at a space).
    local function flush(force, brk)
        if not started and not force then return end
        rows[#rows + 1] = {
            segs = segs, h = (rowh > 0 and rowh or faces.reg.h) + LINEGAP,
            indent = indent, first = firstline,
            marker = firstline and blk.marker or nil,
            bullet = firstline and blk.bullet or nil,
            quote = (blk.kind == "quote"),
            brk = brk,
        }
        firstline = false
        segs, linew, started, rowh, pendsp = {}, 0, false, 0, false
    end

    for __, run in ipairs(blk.runs) do
        if run.br then
            flush(true)
        else
            local fc, col = face_for(blk.kind, run.style)
            local text = run.text
            local pos, len = 1, #text
            while pos <= len do
                local a, b = text:find("%s+", pos)
                if a == pos then
                    if started then pendsp = true end
                    pos = b + 1
                else
                    local wend = a and a - 1 or len
                    local word = text:sub(pos, wend)
                    local function put(t, tw)       -- t on this line, after a pending space
                        if pendsp and started then
                            segs[#segs + 1] = { text = " ", fc = faces.reg, col = col, w = SPW }
                            linew = linew + SPW
                        end
                        pendsp = false
                        segs[#segs + 1] = { text = t, fc = fc, col = col, w = tw }
                        linew = linew + tw
                        if fc.h > rowh then rowh = fc.h end
                        started = true
                    end
                    while true do
                        local shown = word:find(SHY, 1, true) and word:gsub(SHY, "") or word
                        local ww = word_w(fc, shown)
                        local spw = (pendsp and started) and SPW or 0
                        if linew + spw + ww <= avail then
                            put(shown, ww)
                            break
                        end
                        -- Too long for what is left of the line: the longest
                        -- head (ending in a hyphen) that still fits goes here.
                        local room, best, bestw = avail - linew - spw, nil, -1
                        for __, b in ipairs(break_points(word)) do
                            local hw = word_w(fc, b.head)
                            if hw <= room and hw > bestw then best, bestw = b, hw end
                        end
                        if best then
                            put(best.head, bestw)
                            flush(false, best.added and "added" or "hyphen")
                            word = best.tail
                        elseif started then
                            flush(false)            -- try again on a line of its own
                            pendsp = false
                        else
                            put(shown, ww)          -- wider than a line: let it stick out
                            break
                        end
                    end
                    pos = wend + 1
                end
            end
        end
    end
    flush(false)
    return rows
end

local function block_gap(kind)
    if kind == "h1" or kind == "h2" or kind == "h3" then return math.floor(base_size * 0.8) end
    if kind == "hr" then return math.floor(base_size * 0.5) end
    return math.floor(base_size * 0.45)
end

-- Scale (iw,ih) to fit a (maxw,maxh) box, preserving aspect. Without allow_up
-- the image is never enlarged past its natural size.
local function fit_image(iw, ih, maxw, maxh, allow_up)
    if iw <= 0 or ih <= 0 then return maxw, maxh end
    local s = math.min(maxw / iw, maxh / ih)
    if not allow_up and s > 1 then s = 1 end
    return math.max(1, math.floor(iw * s + 0.5)), math.max(1, math.floor(ih * s + 0.5))
end

local function layout_chapter(blocks, text_only)
    local rows, y = {}, 0
    local first_row = {}            -- block index -> its first row
    for bi, blk in ipairs(blocks) do
        first_row[bi] = #rows + 1
        if bi > 1 then y = y + block_gap(blk.kind) end
        if blk.kind == "hr" then
            rows[#rows + 1] = { segs = {}, h = 14, rule = true, indent = 0, top = y }
            y = y + 14
        elseif blk.kind == "img" and text_only then
            rows[#rows + 1] = { segs = {}, h = 1, top = y }     -- no text to find
            y = y + 1
        elseif blk.kind == "img" then
            local rec = blk.imgpath and load_image(blk.imgpath)
            if rec then
                local dw, dh = fit_image(rec.w, rec.h, content_w, content_h, false)
                rows[#rows + 1] = { image = rec.img, dw = dw, dh = dh, h = dh, top = y }
                y = y + dh
            else
                local ph = { kind = "p", indent = 0,
                             runs = { { text = _("[image]"), style = "ital" } } }
                for __, r in ipairs(wrap_block(ph)) do
                    r.top = y; y = y + r.h; rows[#rows + 1] = r
                end
            end
        else
            for __, r in ipairs(wrap_block(blk)) do
                r.top = y; y = y + r.h
                rows[#rows + 1] = r
            end
        end
    end
    return rows, y, first_row
end

-- A cover page: the image centred in the content area, or a text fallback.
local function layout_cover(path)
    local rec = path and load_image(path)
    if rec then
        local dw, dh = fit_image(rec.w, rec.h, content_w, content_h, true)
        -- Full-height row; the draw loop centres the image within r.h.
        return { { image = rec.img, dw = dw, dh = dh, h = content_h, top = 0 } }, content_h
    end
    local ph = { kind = "p", indent = 0,
                 runs = { { text = _("[cover image unavailable]"), style = "ital" } } }
    local rows, y = {}, 0
    for __, r in ipairs(wrap_block(ph)) do r.top = y; y = y + r.h; rows[#rows + 1] = r end
    return rows, y
end

local function paginate(rows)
    local pages, i, n = {}, 1, #rows
    while i <= n do
        local top0 = rows[i].top
        local j = i
        while j + 1 <= n and (rows[j + 1].top + rows[j + 1].h - top0) <= content_h do
            j = j + 1
        end
        pages[#pages + 1] = { first = i, last = j, top0 = top0 }
        i = j + 1
    end
    if #pages == 0 then pages[1] = { first = 1, last = 0, top0 = 0 } end
    return pages
end

------------------------------------------------------------------ state / nav
local w
local state = {
    chap = 1, page = 1, rows = {}, pages = {}, msg = nil,
    path = nil, markfile = nil, marks = { resume = nil, list = {} },
    menu = nil, menuhot = nil, input = nil, toc = nil, quit = false,
}

-- A chapter's blocks and anchors; also sets the hyphenation language for
-- laying it out: <html lang> or xml:lang, else the book's dc:language.
local function chapter_blocks(e)
    local html = book.arc:read(e.html)
    if not html then
        hyph_lang = nil
        return { { kind = "p", runs = { { style = "ital",
                 text = (_("%s is missing from this book.")):format(basename(e.html)) } } } }, {}
    end
    local dir = e.html:match("^(.*/)") or ""
    local tag = html:match("<html[^>]-xml:lang%s*=%s*[\"'](.-)[\"']")
             or html:match("<html[^>]-%slang%s*=%s*[\"'](.-)[\"']")
    hyph_lang = hyph_for(tag) or hyph_for(book.lang)
    return parse_chapter(html, dir)
end

local function open_chapter(idx, frag)
    if #book.spine == 0 then return end
    idx = math.max(1, math.min(idx, #book.spine))
    state.chap = idx
    state.anchor_rows = {}          -- anchor id -> the row it starts at
    book.images = {}                -- drop the old chapter's decoded images
    state.first_row = {}            -- block -> its first row
    state.came_to = nil
    local e = book.spine[idx]
    if e.cover then
        state.rows = layout_cover(e.cover)
    else
        local rows, height, first_row
        local fine, blocks, anchors = pcall(chapter_blocks, e)
        if fine then fine, rows, height, first_row = pcall(layout_chapter, blocks) end
        if not fine then                                        -- a damaged one: the others can be read
            blocks = { { kind = "p", runs = { { text = _("This chapter is damaged."), style = "ital" } } } }
            anchors = {}
            rows, height, first_row = layout_chapter(blocks)
        end
        state.rows, state.first_row = rows, first_row
        for id, bi in pairs(anchors) do
            state.anchor_rows[id] = first_row[bi] or #rows
        end
    end
    state.pages = paginate(state.rows)
    state.page = 1
    local ar = frag and state.anchor_rows[frag]
    if ar then
        for p, pg in ipairs(state.pages) do
            if ar >= pg.first and ar <= pg.last then state.page = p; break end
        end
    end
    collectgarbage()                -- reclaim the previous chapter's image buffers
end

-- Where the page begins, however large the text is: the block its first row
-- is in, and how far into it (in thousandths).
-- After a jump the place jumped to, which need not begin its page: else each
-- change of the size would go back a little.
local function place()
    local pg, fr, at = state.pages[state.page], state.first_row, state.came_to
    if at and at.page == state.page then return at.block, at.part end
    if not pg or #fr == 0 then return 1, 0 end
    local lo, hi = 1, #fr
    while lo < hi do
        local mid = (lo + hi + 1) // 2
        if fr[mid] <= pg.first then lo = mid else hi = mid - 1 end
    end
    local rows = (fr[lo + 1] or #state.rows + 1) - fr[lo]
    return lo, rows > 0 and math.min(999, (pg.first - fr[lo]) * 1000 // rows) or 0
end

local function page_of_place(block, part)
    local fr = state.first_row
    if #fr == 0 then return nil end
    block = math.max(1, math.min(block, #fr))
    local rows = (fr[block + 1] or #state.rows + 1) - fr[block]
    -- (rounded up: the row that began the page, not the one before)
    local row = math.min(#state.rows, fr[block] + math.max(0, math.min(rows - 1, (part * rows + 999) // 1000)))
    for p, pg in ipairs(state.pages) do
        if row >= pg.first and row <= pg.last then return p end
    end
end

local function go_to_place(block, part)
    local p = page_of_place(block, part)
    if not p then return end
    state.page = p
    state.came_to = { page = p, block = block, part = part }
end

-- The same chapter and text, laid out again.
local function lay_again()
    if #book.spine == 0 then return end
    local block, part = place()
    open_chapter(state.chap)
    go_to_place(block, part)
end

-- A place kept in a file: with its block since 2027.1, before with the page only.
local function go_to_mark(m)
    open_chapter(m.chap)
    state.page = math.max(1, math.min(m.page, #state.pages))
    if m.block then go_to_place(m.block, m.part) end
end

local function next_page()
    if state.page < #state.pages then state.page = state.page + 1
    elseif state.chap < #book.spine then open_chapter(state.chap + 1) end
end
local function prev_page()
    if state.page > 1 then state.page = state.page - 1
    elseif state.chap > 1 then
        open_chapter(state.chap - 1)
        state.page = #state.pages
    end
end

local function set_size(sz)
    sz = math.max(12, math.min(32, sz))
    if sz == base_size then return end
    base_size = sz
    load_faces(sz)
    build_adv(w)
    lay_again()
end

-- Re-apply font family / size / colours after a settings change: rebuild the
-- faces and re-lay-out the current chapter (seg colours are baked at layout).
local function apply_settings()
    load_faces(base_size)
    build_adv(w)
    lay_again()
end

------------------------------------------------------------------ bookmarks (per-book, persisted)
-- One file per book under $LOCALAPPDATA/epubreader (= ~/.config/epubreader),
-- named by a hash of the book's full path. Lua cannot create directories, so we
-- lean on sys.mkdir; if the directory cannot be made, persistence quietly no-ops
-- and reading still works.
local cfg_dir

-- Global per-user settings (font, size, colours) at <cfg_dir>/settings,
-- a key=value file like the system appearance config. The Settings dialog
-- (settings.ui, shown by the system form dialog) edits the same file.

-- A colour from the file: "rrggbb" (what the form writes), "#rrggbb" or "0x..".
local function parse_color(v, dflt)
    if not v then return dflt end
    v = v:gsub("^#", ""):gsub("^0[xX]", "")
    return tonumber(v, 16) or dflt
end

local function load_settings()
    if not cfg_dir then return end
    local fh = io.open(cfg_dir .. "/settings", "r")
    if not fh then return end
    local kv = {}
    for line in fh:lines() do
        local k, v = line:match("^(%w+)%s*=%s*(.-)%s*$")
        if k then kv[k] = v end
    end
    fh:close()
    if kv.theme then apply_theme_palette(kv.theme) end        -- palette first,
    if kv.font and kv.font ~= "" then font_path = kv.font end
    if kv.size then base_size = math.max(12, math.min(32, tonumber(kv.size) or base_size)) end
    C_BG = parse_color(kv.bg, C_BG)                           -- then per-colour overrides
    C_TEXT = parse_color(kv.text, C_TEXT)
    C_MARK = parse_color(kv.mark, C_MARK)
    C_MARK_LABEL = parse_color(kv.mark_label, C_MARK_LABEL)
    if kv.hyphenate then hyphenate = kv.hyphenate ~= "0" end
end

local function save_settings()
    if not cfg_dir then return end
    local fh = io.open(cfg_dir .. "/settings.tmp", "w")
    if not fh then return end
    fh:write(string.format("theme=%s\n", current_theme))
    fh:write(string.format("font=%s\n", font_path))
    fh:write(string.format("size=%d\n", base_size))
    fh:write(string.format("bg=%06x\n", C_BG & 0xffffff))
    fh:write(string.format("text=%06x\n", C_TEXT & 0xffffff))
    fh:write(string.format("mark=%06x\n", C_MARK & 0xffffff))
    fh:write(string.format("mark_label=%06x\n", C_MARK_LABEL & 0xffffff))
    fh:write(string.format("hyphenate=%d\n", hyphenate and 1 or 0))
    fh:close()
    os.rename(cfg_dir .. "/settings.tmp", cfg_dir .. "/settings")
end

local function cfg_setup()
    -- Prefer the env (set when launched from a shell); fall back to the home
    -- from /etc/passwd, since applaunch passes no environment.
    local base = os.getenv("LOCALAPPDATA")
    if not base or base == "" then
        local home = os.getenv("HOME")
        if not home or home == "" then home = sys.home() end
        if not home or home == "" then home = "/home" end
        base = home .. "/.config"
    end
    sys.mkdir(base)                        -- ok if it already exists
    local d = base .. "/epubreader"
    if sys.mkdir(d) then cfg_dir = d end   -- nil => persistence disabled
    load_settings()
end

-- FNV-1a over the full path -> 8 hex chars (stable, fits FS_NAME_MAX = 27).
local function book_key(path)
    local h = 2166136261
    for i = 1, #path do
        h = (h ~ string.byte(path, i)) & 0xffffffff
        h = (h * 16777619) & 0xffffffff
    end
    return string.format("%08x", h)
end

local function marks_path(path)
    if not cfg_dir then return nil end
    return cfg_dir .. "/" .. book_key(path) .. ".bm"
end

local function load_marks(path)
    local m = { resume = nil, list = {} }
    local mp = marks_path(path)
    if not mp then return m end
    local fh = io.open(mp, "r")
    if not fh then return m end
    for line in fh:lines() do
        local function num(s) return math.tointeger(tonumber(s)) or 1 end
        local c, p, label = line:match("^bm%s+(%d+)%s+(%d+)%s+(.*)$")
        local mc, mp2, mb, mf, ml = line:match("^mark%s+(%d+)%s+(%d+)%s+(%d+)%s+(%d+)%s+(.*)$")
        if c then
            m.list[#m.list + 1] = { chap = num(c), page = num(p), label = label }
        elseif mc then
            m.list[#m.list + 1] = { chap = num(mc), page = num(mp2), block = num(mb), part = num(mf), label = ml }
        else
            local rc, rp, rest = line:match("^resume%s+(%d+)%s+(%d+)(.*)$")
            if rc then
                m.resume = { chap = num(rc), page = num(rp) }
                local rb, rf = rest:match("^%s+(%d+)%s+(%d+)")
                if rb then m.resume.block, m.resume.part = num(rb), num(rf) end
            end
        end
    end
    fh:close()
    return m
end

local function save_marks()
    local mp = state.markfile
    if not mp then return end
    local fh = io.open(mp .. ".tmp", "w")
    if not fh then return end
    fh:write("# ", state.path or "", "\n")
    if state.marks.resume then
        local r = state.marks.resume
        fh:write(string.format("resume %d %d", r.chap, r.page), r.block and string.format(" %d %d", r.block, r.part) or "", "\n")
    end
    for __, b in ipairs(state.marks.list) do
        if b.block then fh:write(string.format("mark %d %d %d %d %s\n", b.chap, b.page, b.block, b.part, b.label))
        else fh:write(string.format("bm %d %d %s\n", b.chap, b.page, b.label)) end
    end
    fh:close()
    os.rename(mp .. ".tmp", mp)
end

local function save_resume()
    if not state.markfile then return end
    local block, part = place()
    state.marks.resume = { chap = state.chap, page = state.page, block = block, part = part }
    save_marks()
end

local function open_book(path)
    if state.path then save_resume() end       -- remember the old book's place
    local b, err = load_book(path)
    if not b then return false, err end
    state.path = path
    state.markfile = marks_path(path)
    state.marks = load_marks(path)
    state.msg = nil
    state.find = nil
    local r = state.marks.resume
    if r then
        go_to_mark(r)
    else
        open_chapter(1)
    end
    return true
end

-- open_book, where a damaged book is an answer too, not the program's end.
local function try_book(path)
    local ran, okk, err = pcall(open_book, path)
    if not ran then return false, okk end
    return okk, err
end

local function do_open()
    local f = gfx.openfile(".epub")
    if not f then return end
    local okk, err = try_book(f)
    if not okk then state.msg = _("Could not open: ") .. tostring(err) end
end

local function add_bookmark(label)
    if not state.path then return end
    label = (label or ""):gsub("[\t\r\n]", " ")
    if label == "" then label = string.format(_("Ch %d p %d"), state.chap, state.page) end
    local block, part = place()
    state.marks.list[#state.marks.list + 1] =
        { chap = state.chap, page = state.page, label = label, block = block, part = part }
    save_marks()
end

local function jump_bookmark(b)
    go_to_mark(b)
end

local function delete_bookmark(idx)
    table.remove(state.marks.list, idx)
    save_marks()
end

local function begin_label()
    if not state.path then return end
    -- TRANSLATORS: a new bookmark's label: chapter and page.
    local def = string.format(_("Ch %d p %d"), state.chap, state.page)
    state.input = { buf = def, caret = #def }
end

------------------------------------------------------------------ search
-- state.find = { q = <lowercased query>, raw = <as typed>,
--                chap, row, pos = <last hit>, miss = <true if not found>,
--                counts = { [chap] = hits }, total, size = <text size counted at> }

-- Plain text of one laid-out row: its word and space segments joined.
local function row_text(r)
    if not r or not r.segs or #r.segs == 0 then return nil end
    local t = {}
    for i, s in ipairs(r.segs) do t[i] = s.text end
    return table.concat(t)
end

-- A row's text for running on into the next row, and what goes between:
-- a line broken at a space joins with one; a word we hyphenated loses its
-- hyphen and joins directly; a word's own hyphen stays, joined directly.
local function row_join(r, t)
    if r.brk == "added" then return t:sub(1, -2), "" end
    if r.brk == "hyphen" then return t, "" end
    return t, " "
end

-- The lowered text of row i of rows, followed by the next row's, as words
-- run on. Returns the text, and the length of row i's own part.
local function row_pair(rows, i)
    local t = row_text(rows[i])
    if not t then return nil end
    t = lower(t)
    local nt = row_text(rows[i + 1])
    if not nt then return t, #t end
    local tj, sep = row_join(rows[i], t)
    return tj .. sep .. lower(nt), #tj
end

-- Cheap pre-check before laying a chapter out: does its tag-stripped text
-- contain q? Lets the search skip chapters without paying for layout.
local function chapter_has(e, q)
    if not e.html then return false end
    local html = book.arc:read(e.html)
    if not html then return false end
    local body = html:match("<body.->(.*)</body>") or html
    local txt = lower(unescape((body:gsub("<[^>]*>", " ")))):gsub("%s+", " ")
    return txt:find(q, 1, true) ~= nil
end

-- First hit of q in the current chapter's rows, starting at row ri, char from.
-- A line break counts as one space, so a phrase may continue onto the next row.
local function find_in_rows(q, ri, from)
    local rows = state.rows
    for i = ri, #rows do
        local hay, own = row_pair(rows, i)
        if hay then
            local a = hay:find(q, (i == ri) and from or 1, true)
            if a and a <= own then return i, a end
        end
    end
end

-- Hits of q in rows: all of them, or (with upto_row) those before the hit
-- at row upto_row, char upto_pos.
local function count_in_rows(rows, q, upto_row, upto_pos)
    local n = 0
    for i = 1, upto_row or #rows do
        local hay, own = row_pair(rows, i)
        if hay then
            local p = 1
            while true do
                local a = hay:find(q, p, true)
                if not a or a > own then break end
                if i == upto_row and a >= upto_pos then return n end
                n = n + 1
                p = a + 1
            end
        end
    end
    return n
end

-- Hits of q in every chapter, counted once per search (and again after the
-- text size changed, which changes the rows): chapters without q in their
-- text are skipped; the others are laid out text-only, the reader's own
-- chapter left as it is.
local function count_hits(f)
    if f.counts and f.size == base_size then return end
    f.counts, f.total, f.size = {}, 0, base_size
    local keep = hyph_lang
    for c, e in ipairs(book.spine) do
        local n = 0
        if c == state.chap then
            n = count_in_rows(state.rows, f.q)
        elseif chapter_has(e, f.q) then
            n = count_in_rows((layout_chapter(chapter_blocks(e), true)), f.q)
        end
        f.counts[c] = n
        f.total = f.total + n
    end
    hyph_lang = keep
end

-- "3 of 12": the current hit's number in the book.
local function hit_number(f)
    count_hits(f)
    local n = 0
    for c = 1, f.chap - 1 do n = n + (f.counts[c] or 0) end
    return n + count_in_rows(state.rows, f.q, f.row, f.pos) + 1, f.total
end

local function page_of_row(ri)
    for p, pg in ipairs(state.pages) do
        if ri >= pg.first and ri <= pg.last then return p end
    end
    return 1
end

-- Advance to the next hit after the last one (or from the top of this page for
-- a new search), across chapters, wrapping past the end of the book once.
local function find_next()
    local f = state.find
    if not f or f.q == "" or #book.spine == 0 then return end
    local q, n = f.q, #book.spine
    local home_chap, home_page = state.chap, state.page
    local ri, from
    if f.chap == state.chap and f.row then
        ri, from = f.row, f.pos + 1
    else
        local pg = state.pages[state.page]
        ri, from = pg and pg.first or 1, 1
    end
    for step = 0, n do
        local c = (home_chap - 1 + step) % n + 1
        if step > 0 then ri, from = 1, 1 end
        if step == 0 or chapter_has(book.spine[c], q) then
            if c ~= state.chap then open_chapter(c) end
            local r, a = find_in_rows(q, ri, from)
            if r then
                f.chap, f.row, f.pos, f.miss = c, r, a, false
                state.page = page_of_row(r)
                return
            end
        end
    end
    f.miss = true                         -- nothing anywhere: put the reader back
    if state.chap ~= home_chap then open_chapter(home_chap) end
    state.page = math.max(1, math.min(home_page, #state.pages))
end

local function begin_find()
    if not state.path then return end
    local def = state.find and state.find.raw or ""
    state.input = { buf = def, caret = #def, kind = "find" }
end

local function start_find(raw)
    local q = lower((raw:gsub("^%s+", ""):gsub("%s+$", ""):gsub("%s+", " ")))
    if q == "" then state.find = nil; return end
    state.find = { q = q, raw = raw }
    find_next()
end

-- Char ranges {a, b, srow, spos} of hits to highlight on row ri: matches that
-- start here (clipped at the row end), plus the tail of one begun on the
-- previous row. srow/spos say where the match starts, to spot the current hit.
local function row_hits(ri, q)
    local rows, hits = state.rows, {}
    local t = row_text(rows[ri])
    if not t then return hits end
    local hay, own = row_pair(rows, ri)
    local p = 1
    while true do
        local a, b = hay:find(q, p, true)
        if not a or a > own then break end
        hits[#hits + 1] = { a, math.min(b, own), ri, a }
        p = a + 1
    end
    if ri > 1 and row_text(rows[ri - 1]) then
        local h2, pown = row_pair(rows, ri - 1)
        local sep = #h2 - pown - #t                 -- what joins the two rows
        p = 1
        while true do
            local a, b = h2:find(q, p, true)
            if not a or a > pown then break end
            if b > pown + sep then hits[#hits + 1] = { 1, b - pown - sep, ri - 1, a } end
            p = a + 1
        end
    end
    return hits
end

-- Pixel offset within row r of the left edge of char k (1-based).
local function row_x(r, k)
    local x, pos = 0, 0
    for __, s in ipairs(r.segs) do
        local n = #s.text
        if k - 1 <= pos + n then return x + word_w(s.fc, s.text:sub(1, k - 1 - pos)) end
        x, pos = x + s.w, pos + n
    end
    return x
end

------------------------------------------------------------------ settings dialog
-- The Settings dialog is a Qt Designer form (settings.ui, next to this script)
-- shown by the system form dialog. It reads and writes our settings file
-- itself (keeping keys it does not know, like theme); we apply what it returns.
local SETTINGS_UI = ((arg and arg[0] or ""):match("^(.*)/") or ".") .. "/settings.ui"

local function open_settings()
    save_settings()                 -- the file shows exactly what is on screen
    local r, err = gfx.form(SETTINGS_UI, cfg_dir and (cfg_dir .. "/settings") or nil)
    if not r then
        if err then gfx.error(_("Settings: ") .. err) end
        return
    end
    -- The form's font field offers TrueType fonts only (its filter is .ttf:
    -- gfx.loadfont cannot draw the .rfn bitmap fonts). Still keep the current
    -- font unless the new one loads, e.g. a hand-edited settings file.
    if r.font and r.font ~= "" and r.font ~= font_path and gfx.loadfont(r.font, base_size) then
        font_path = r.font
    end
    base_size = math.max(12, math.min(32, tonumber(r.size) or base_size))
    C_BG = parse_color(r.bg, C_BG)
    C_TEXT = parse_color(r.text, C_TEXT)
    C_MARK = parse_color(r.mark, C_MARK)
    C_MARK_LABEL = parse_color(r.mark_label, C_MARK_LABEL)
    if r.hyphenate then hyphenate = r.hyphenate ~= "0" end
    save_settings()                 -- in case the font was refused
    apply_settings()
end

local function toggle_theme()
    apply_theme_palette(current_theme == "day" and "night" or "day")
    save_settings()
    apply_settings()        -- re-layout so baked text colours pick up the new palette
end

------------------------------------------------------------------ menus
local TITLES = { "File", "Contents", "Bookmarks" }   -- shown as _(title)
local TITLE_TEXT = { File = _("File"), Contents = _("Contents"), Bookmarks = _("Bookmarks") }
local ITEM_H = 24
local bar = {}             -- [i] = { title, x, w } for the menu-bar titles

------------------------------------------------------------------ contents (TOC)
local TOC_W     = 230
local TOC_ROW_H = 26
local function toc_geom()
    local x, y = 0, MENU_H
    local h = WIN_H - MENU_H
    local rows_top = y + 34
    local vis = math.max(1, (y + h - 8 - rows_top) // TOC_ROW_H)
    return x, y, TOC_W, h, rows_top, TOC_ROW_H, vis
end

-- The contents entry being read: the last one of this chapter whose anchor
-- (if it has one) is on this page or before it.
local function toc_current()
    local cur
    local pg = state.pages[state.page]
    for i, t in ipairs(book.toc or {}) do
        if t.chap == state.chap then
            local r = t.frag and state.anchor_rows and state.anchor_rows[t.frag]
            if not r or (pg and r <= pg.last) or not cur then cur = i end
        end
    end
    return cur
end

local function open_toc()
    if not book.toc or #book.toc == 0 then return end
    local sel = toc_current() or 1
    local __, __, __, __, __, __, vis = toc_geom()
    state.toc = { sel = sel, top = (sel > vis) and (sel - vis + 1) or 1 }
end

local function menu_items(which)
    local items = {}
    if which == "File" then
        items[1] = { label = _("Open a book..."), key = "o", act = "open" }
        items[2] = { label = _("Find..."),        key = "/", act = "find" }
        items[3] = { label = _("Day / Night"),    key = "d", act = "theme" }
        items[4] = { label = _("Settings..."),    key = "s", act = "settings" }
        items[5] = { label = _("Quit"),           key = "q", act = "quit" }
    else
        items[1] = { label = _("Add bookmark..."), key = "b", act = "add" }
        items[2] = { sep = true }
        if #state.marks.list == 0 then
            items[3] = { label = _("(no bookmarks yet)"), disabled = true }
        else
            for i, b in ipairs(state.marks.list) do
                items[#items + 1] =
                    { label = b.label, sub = string.format(_("ch %d p %d"), b.chap, b.page), bm = i }
            end
        end
    end
    return items
end

local function menu_nav(dir)
    local items = menu_items(state.menu)
    local n = #items
    if n == 0 then state.menuhot = nil; return end
    local i = state.menuhot or (dir >= 0 and 0 or n + 1)
    for __ = 1, n do
        i = i + (dir < 0 and -1 or 1)
        if i < 1 then i = n elseif i > n then i = 1 end
        local it = items[i]
        if it and not it.sep and not it.disabled then state.menuhot = i; return end
    end
    state.menuhot = nil
end

local function open_menu(which)
    state.menu = which
    state.menuhot = nil
    menu_nav(1)
end

local function drop_hit(x, y)
    if not state.dropx then return nil end
    if x < state.dropx or x >= state.dropx + state.dropw then return nil end
    if y < state.dropy + 2 then return nil end
    local i = (y - (state.dropy + 2)) // ITEM_H + 1
    local it = menu_items(state.menu)[i]
    if it and not it.sep and not it.disabled then return i end
    return nil
end

local function menu_activate(which, i)
    local it = i and menu_items(which)[i]
    if not it or it.sep or it.disabled then return end
    state.menu = nil
    if it.act == "open" then do_open()
    elseif it.act == "theme" then toggle_theme()
    elseif it.act == "find" then begin_find()
    elseif it.act == "settings" then open_settings()
    elseif it.act == "quit" then state.quit = true
    elseif it.act == "add" then begin_label()
    elseif it.bm then jump_bookmark(state.marks.list[it.bm]) end
end

local function menu_delete()
    if state.menu ~= "Bookmarks" then return end
    local it = state.menuhot and menu_items("Bookmarks")[state.menuhot]
    if it and it.bm then
        delete_bookmark(it.bm)
        state.menuhot = nil
        menu_nav(1)
    end
end

------------------------------------------------------------------ draw
-- Truncate a string with an ellipsis to fit maxw pixels in the current font.
local function clip_text(s, maxw)
    if w:textwidth(s, 1) <= maxw then return s end
    while #s > 1 and w:textwidth(s .. "...", 1) > maxw do s = s:sub(1, utf8_back(s, #s + 1) - 1) end
    return s .. "..."
end

local function draw_toc()
    local x, y, ww, hh, rtop, rh, vis = toc_geom()
    w:fill(x, y, ww, hh, C_PANEL)
    w:fill(x + ww - 1, y, 1, hh, C_RULE)             -- divider against the page
    w:setfont(faces.reg.font)
    w:text(x + 14, y + 9, _("Contents"), C_DIM, 1)
    w:fill(x + 12, y + 29, ww - 24, 1, C_RULE)
    local t = state.toc
    local current = toc_current()
    for vi = 0, vis - 1 do
        local i = t.top + vi
        local item = book.toc[i]
        if not item then break end
        local ry = rtop + vi * rh
        local on = (i == t.sel)
        if on then w:fill(x + 4, ry, ww - 8, rh - 2, C_HI) end
        local ix = x + (item.depth or 0) * 16          -- sections indent under their chapter
        if i == current then                         -- bullet marks where you are reading
            w:fill(ix + 10, ry + rh // 2 - 2, 4, 4, on and 0xFFFFFF or C_MARK)
        end
        w:text(ix + 20, ry + (rh - 2 - faces.reg.h) // 2,
               clip_text(item.title, ww - 32 - (ix - x)), on and 0xFFFFFF or C_TEXT, 1)
    end
    if t.top > 1 then w:text(x + ww - 20, y + 9, "^", C_DIM, 1) end
    if t.top + vis - 1 < #book.toc then w:text(x + ww - 20, y + hh - 18, "v", C_DIM, 1) end
end

local function draw_menubar()
    w:fill(0, 0, WIN_W, MENU_H, C_BAR)
    w:fill(0, MENU_H - 1, WIN_W, 1, C_RULE)
    w:setfont(faces.reg.font)
    local ty = (MENU_H - faces.reg.h) // 2
    local x = 10
    bar = {}
    for i, t in ipairs(TITLES) do
        local shown = TITLE_TEXT[t]
        local bw = w:textwidth(shown, 1) + 22
        if state.menu == t then
            w:fill(x, 0, bw, MENU_H - 1, C_HI)
            w:text(x + 11, ty, shown, 0xFFFFFF, 1)
        else
            w:text(x + 11, ty, shown, C_TEXT, 1)
        end
        bar[i] = { title = t, x = x, w = bw }
        x = x + bw + 4
    end
end

local function draw_dropdown()
    local bx = 0
    for __, e in ipairs(bar) do if e.title == state.menu then bx = e.x end end
    local items = menu_items(state.menu)
    w:setfont(faces.reg.font)
    local mw = 150
    for __, it in ipairs(items) do
        if it.label then
            local lw = w:textwidth(it.label, 1) + 28
            if it.sub then lw = lw + w:textwidth(it.sub, 1) + 20
            elseif it.key then lw = lw + 24 end
            if lw > mw then mw = lw end
        end
    end
    if mw > WIN_W - 4 then mw = WIN_W - 4 end
    if bx + mw > WIN_W then bx = WIN_W - mw - 2 end
    local top = MENU_H
    local h = #items * ITEM_H + 4
    w:fill(bx, top, mw, h, C_PANEL)
    w:fill(bx, top, mw, 1, C_RULE)
    w:fill(bx, top + h - 1, mw, 1, C_RULE)
    w:fill(bx, top, 1, h, C_RULE)
    w:fill(bx + mw - 1, top, 1, h, C_RULE)
    state.dropx, state.dropw, state.dropy = bx, mw, top
    local y = top + 2
    local ih = faces.reg.h
    for i, it in ipairs(items) do
        if it.sep then
            w:fill(bx + 8, y + ITEM_H // 2, mw - 16, 1, C_RULE)
        else
            local hot = (i == state.menuhot) and not it.disabled
            if hot then w:fill(bx + 1, y, mw - 2, ITEM_H, C_HI) end
            local col = it.disabled and C_DIM or (hot and 0xFFFFFF or C_TEXT)
            w:setfont(faces.reg.font)
            w:text(bx + 12, y + (ITEM_H - ih) // 2, it.label, col, 1)
            local tag = it.sub or it.key
            if tag then
                local tw = w:textwidth(tag, 1)
                w:text(bx + mw - tw - 10, y + (ITEM_H - ih) // 2, tag,
                       hot and 0xDCE6F5 or C_DIM, 1)
            end
        end
        y = y + ITEM_H
    end
end

local function draw_input()
    local bw, bh = WIN_W - 100, 70
    local bx, by = 50, (WIN_H - bh) // 2
    w:fill(bx, by, bw, bh, C_PANEL)
    w:fill(bx, by, bw, 1, C_TEXT); w:fill(bx, by + bh - 1, bw, 1, C_TEXT)
    w:fill(bx, by, 1, bh, C_TEXT); w:fill(bx + bw - 1, by, 1, bh, C_TEXT)
    w:setfont(faces.reg.font)
    local prompt = (state.input.kind == "find")
        and _("Find in book   (Enter searches, Esc cancels)")
        or  _("Bookmark label   (Enter saves, Esc cancels)")
    w:text(bx + 14, by + 10, prompt, C_DIM, 1)
    local fx, fy = bx + 14, by + 34
    w:fill(fx - 3, fy - 3, bw - 22, faces.reg.h + 8, C_BG)
    w:text(fx, fy, state.input.buf, C_TEXT, 1)
    local cx = fx + w:textwidth(state.input.buf:sub(1, state.input.caret), 1)
    w:fill(cx, fy, 1, faces.reg.h, 0x2060C0)
end

-- The red dashed line + label chip shown when the current page is bookmarked.
local function draw_bookmark_ribbon()
    local bm
    for __, b in ipairs(state.marks.list) do
        local page = b.chap == state.chap and (b.block and page_of_place(b.block, b.part) or b.page)
        if page == state.page then bm = b; break end
    end
    if not bm then return end
    local ly = content_top
    local x = MARGIN
    while x < MARGIN + content_w do                 -- dashed line (no dash primitive)
        local seg = math.min(8, MARGIN + content_w - x)
        w:fill(x, ly, seg, 2, C_MARK)
        x = x + 13                                  -- 8px dash + 5px gap
    end
    local text = (bm.label and bm.label ~= "") and bm.label or _("bookmark")
    w:setfont(faces.reg.font)
    local pad = 8
    local chipw = w:textwidth(text, 1) + pad * 2
    local chiph = faces.reg.h + 6
    local chipx = MARGIN + content_w - chipw
    w:fill(chipx, ly + 3, chipw, chiph, C_MARK)
    w:text(chipx + pad, ly + 6, text, C_MARK_LABEL, 1)
end

local function draw()
    w:fill(0, 0, WIN_W, WIN_H, C_BG)
    if state.msg then
        w:setfont(faces.reg.font)
        w:text(MARGIN, content_top, state.msg, C_TEXT, 1)
    else
        local pg = state.pages[state.page]
        if pg then
            for ri = pg.first, pg.last do
                local r = state.rows[ri]
                local y = content_top + (r.top - pg.top0)
                if r.rule then
                    w:fill(MARGIN, y + r.h // 2, content_w, 2, C_RULE)
                elseif r.image then
                    w:blit(r.image, MARGIN + (content_w - r.dw) // 2,
                           y + (r.h - r.dh) // 2, r.dw, r.dh)
                else
                    if r.quote then w:fill(MARGIN + 2, y, 3, r.h, C_RULE) end
                    if r.first and r.bullet then
                        w:fill(MARGIN + r.indent - 14, y + r.h // 2 - 2, 4, 4, C_TEXT)
                    elseif r.first and r.marker then
                        w:setfont(faces.reg.font)
                        w:text(MARGIN + r.indent - 24, y, tostring(r.marker) .. ".", C_DIM, 1)
                    end
                    local cx = MARGIN + r.indent
                    local f = state.find
                    if f and f.chap == state.chap and not f.miss then
                        for __, h in ipairs(row_hits(ri, f.q)) do
                            local x0 = cx + row_x(r, h[1])
                            local cur = (h[3] == f.row and h[4] == f.pos)
                            w:fill(x0, y, cx + row_x(r, h[2] + 1) - x0, r.h - LINEGAP,
                                   cur and C_FIND_CUR or C_FIND)
                        end
                    end
                    for __, s in ipairs(r.segs) do
                        w:setfont(s.fc.font)
                        w:text(cx, y, s.text, s.col, 1)
                        cx = cx + s.w
                    end
                end
            end
            draw_bookmark_ribbon()
        end
        if #book.spine > 0 then
            w:fill(0, WIN_H - FOOTER_H, WIN_W, 1, C_RULE)
            w:setfont(faces.reg.font)
            local where
            if book.spine[state.chap] and book.spine[state.chap].cover then
                where = _("cover")
            else
                where = string.format(_("ch %d/%d"), state.chap, #book.spine)
            end
            local foot
            if state.find then                    -- search status replaces the footer
                foot = state.find.miss
                    and string.format(_('"%s" not found   (Esc clears)'), state.find.raw)
                    or  string.format(_('find "%s"   %d of %d   F3 next, Esc clears'),
                                      state.find.raw, hit_number(state.find))
            else
                -- TRANSLATORS: the footer: book, chapter, page, bookmark count.
                foot = string.format(_("%s   %s   page %d/%d   [%d bm]"),
                    book.title, where, state.page, #state.pages, #state.marks.list)
            end
            w:text(MARGIN, WIN_H - FOOTER_H + 5, clip_text(foot, WIN_W - 2 * MARGIN), C_DIM, 1)
        end
    end
    draw_menubar()
    if state.toc then draw_toc() end
    if state.menu then draw_dropdown() end
    if state.input then draw_input() end
    w:show()
end

------------------------------------------------------------------ events
local function normal_key(e)
    local sc, c = e.scancode, e.char
    if sc == 0x01 and state.find then state.find = nil         -- Esc clears a search first
    elseif sc == 0x01 or c == "q" then state.quit = true
    elseif sc == 0x3D then                                       -- F3: next hit
        if state.find then find_next() else begin_find() end
    elseif c == "/" then begin_find()
    elseif sc == 0x39 or sc == 0x4D or sc == 0x51 then next_page()
    elseif sc == 0x4B or sc == 0x49 then prev_page()
    elseif sc == 0x47 then state.page = 1
    elseif sc == 0x4F then state.page = #state.pages
    elseif c == "n" then open_chapter(state.chap + 1)
    elseif c == "p" then open_chapter(state.chap - 1)
    elseif c == "o" then do_open()
    elseif c == "s" then open_settings()
    elseif c == "b" then begin_label()
    elseif c == "m" then open_menu("Bookmarks")
    elseif c == "f" then open_menu("File")
    elseif c == "t" then open_toc()
    elseif c == "d" then toggle_theme()
    elseif c == "+" or c == "=" then set_size(base_size + 2)
    elseif c == "-" then set_size(base_size - 2)
    end
end

-- A menu-bar title was clicked: "Contents" is the sidebar, not a dropdown,
-- so it closes any open menu first; the others drop their menu down (and
-- close the sidebar). Every click on the bar comes here, whatever is open.
local function open_title(title)
    if title == "Contents" then
        state.menu = nil
        open_toc()
    else
        state.toc = nil
        open_menu(title)
    end
end

-- The bar title under x, or nil.
local function bar_title_at(x)
    for __, b in ipairs(bar) do
        if x >= b.x and x < b.x + b.w then return b.title end
    end
    return nil
end

local function mouse_press(e)
    if e.y < MENU_H then
        local title = bar_title_at(e.x)
        if title then open_title(title) end
    elseif e.y >= content_top then
        if e.x > WIN_W * 2 // 3 then next_page()
        elseif e.x < WIN_W // 3 then prev_page() end
    end
end

local function menu_event(e)
    if e.type == "key" and e.pressed then
        local sc, c = e.scancode, e.char
        if sc == 0x01 then state.menu = nil
        elseif sc == 0x50 then menu_nav(1)
        elseif sc == 0x48 then menu_nav(-1)
        elseif sc == 0x4B then open_menu("File")
        elseif sc == 0x4D then open_menu("Bookmarks")
        elseif sc == 0x1C then menu_activate(state.menu, state.menuhot)
        elseif sc == 0x53 then menu_delete()
        elseif c == "q" then state.menu = nil; state.quit = true
        end
    elseif e.type == "mouse" then
        if e.kind == "move" then
            local i = drop_hit(e.x, e.y)
            if i then state.menuhot = i end
        elseif e.kind == "press" and e.left then
            if e.y < MENU_H then
                local title = bar_title_at(e.x)
                if title then open_title(title) else state.menu = nil end
            else
                local i = drop_hit(e.x, e.y)
                if i then menu_activate(state.menu, i) else state.menu = nil end
            end
        end
    elseif e.type == "focus" and not e.focused then
        state.menu = nil
    end
end

local function input_event(e)
    if e.type ~= "key" or not e.pressed then return end
    local inp = state.input
    local sc, c = e.scancode, e.char
    if sc == 0x01 then
        state.input = nil
    elseif sc == 0x1C then
        local buf = inp.buf
        state.input = nil
        if inp.kind == "find" then start_find(buf) else add_bookmark(buf) end
    elseif sc == 0x0E then
        if inp.caret > 0 then
            local a = utf8_back(inp.buf, inp.caret + 1)
            inp.buf = inp.buf:sub(1, a - 1) .. inp.buf:sub(inp.caret + 1)
            inp.caret = a - 1
        end
    elseif sc == 0x53 then
        if inp.caret < #inp.buf then
            local __, len = utf8_at(inp.buf, inp.caret + 1)
            inp.buf = inp.buf:sub(1, inp.caret) .. inp.buf:sub(inp.caret + 1 + len)
        end
    elseif sc == 0x4B then
        if inp.caret > 0 then inp.caret = utf8_back(inp.buf, inp.caret + 1) - 1 end
    elseif sc == 0x4D then
        if inp.caret < #inp.buf then
            local __, len = utf8_at(inp.buf, inp.caret + 1)
            inp.caret = inp.caret + len
        end
    elseif sc == 0x47 then inp.caret = 0
    elseif sc == 0x4F then inp.caret = #inp.buf
    elseif c and c ~= "" and not e.ctrl then
        local cp = utf8_at(c, 1)
        if cp >= 0x20 and cp ~= 0x7F and utf8.len(inp.buf) < 48 then
            inp.buf = inp.buf:sub(1, inp.caret) .. c .. inp.buf:sub(inp.caret + 1)
            inp.caret = inp.caret + #c
        end
    end
end

-- Contents sidebar events -----------------------------------------------------
local function toc_jump()
    local item = book.toc[state.toc.sel]
    state.toc = nil
    if item then open_chapter(item.chap, item.frag) end
end

local function toc_event(e)
    local t = state.toc
    if e.type == "key" and e.pressed then
        local sc = e.scancode
        local __, __, __, __, __, __, vis = toc_geom()
        if sc == 0x01 or e.char == "t" then state.toc = nil; return
        elseif sc == 0x48 then t.sel = math.max(1, t.sel - 1)
        elseif sc == 0x50 then t.sel = math.min(#book.toc, t.sel + 1)
        elseif sc == 0x49 then t.sel = math.max(1, t.sel - vis)          -- PgUp
        elseif sc == 0x51 then t.sel = math.min(#book.toc, t.sel + vis)  -- PgDn
        elseif sc == 0x47 then t.sel = 1
        elseif sc == 0x4F then t.sel = #book.toc
        elseif sc == 0x1C then toc_jump(); return                        -- Enter
        end
        if t.sel < t.top then t.top = t.sel                             -- keep visible
        elseif t.sel > t.top + vis - 1 then t.top = t.sel - vis + 1 end
    elseif e.type == "mouse" and e.kind == "press" and e.left then
        local x, y, ww, hh, rtop, rh = toc_geom()
        if e.y < MENU_H then                                             -- the menu bar
            local title = bar_title_at(e.x)
            if title and title ~= "Contents" then open_title(title)
            else state.toc = nil end                                     -- Contents again: close
            return
        end
        if e.x < x or e.x >= x + ww or e.y < y or e.y >= y + hh then
            state.toc = nil; return                                      -- click outside closes
        end
        if e.y >= rtop then
            local i = t.top + (e.y - rtop) // rh
            if i >= 1 and i <= #book.toc then t.sel = i; toc_jump() end
        end
    end
end

------------------------------------------------------------------ self-test
-- lua --pack /apps/epubreader .../epubreader.lua --test (no user)
local function self_test()
    local ok = true
    local function check(cond, what, got)
        print(("epubreader: %s %s (got %s)"):format(cond and "PASS" or "FAIL", what, tostring(got)))
        ok = ok and cond
    end
    local base = "/tmp/epubtest"
    os.execute("rm -rf " .. base .. "; mkdir -p " .. base .. "/META-INF " .. base .. "/OPS/text")
    local function write(name, s) local f = assert(io.open(base .. "/" .. name, "wb")) f:write(s) f:close() end
    local long = {}
    for i = 1, 60 do long[i] = ("<p>Paragraph %d of the long chapter, with words enough for more than a line of it.</p>"):format(i) end
    write("META-INF/container.xml", '<container><rootfiles><rootfile full-path="OPS/b.opf"/></rootfiles></container>')
    write("OPS/b.opf", '<package><metadata><dc:title>Test &#x-1; &#xFFFFFFFFFFFFFFFF;book</dc:title></metadata><manifest>'
        .. '<item id="a(1" href="toc.ncx" media-type="application/x-dtbncx+xml"/><item id="c1" href="text/chapter%20one.html"/>'
        .. '<item id="c2" href="text/a&amp;b.html"/><item id="c3" href="text/gone.html"/><item id="c4" href="text/"/></manifest>'
        .. '<spine toc="a(1"><itemref idref="c1"/><itemref idref="c2"/><itemref idref="c3"/><itemref idref="c4"/></spine></package>')
    write("OPS/toc.ncx", '<ncx><navMap><navPoint><navLabel><text>One</text></navLabel><content src="text/chapter%20one.html#h%31"/></navPoint>'
        .. '<navPoint><navLabel><text>Two</text></navLabel><content src="./text/a&amp;b.html"/></navPoint></navMap></ncx>')
    write("OPS/text/chapter one.html", "<html><body><p>before</p><!-- <b>one --><p id='h1'>between</p><!-- two --><p>after</p></body></html>")
    write("OPS/text/a&b.html", "<html><body>" .. table.concat(long) .. "</body></html>")
    os.execute("cd " .. base .. " && zip -q -r ../epubtest.epub META-INF OPS")
    cfg_dir = nil                                       -- the user's marks stay as they are
    local okk, err = try_book("/tmp/epubtest.epub")
    check(okk and #book.spine == 4, "a book with escaped names and odd parts opens", err)
    if okk then
        local function text() local t = {} for i, r in ipairs(state.rows) do t[i] = row_text(r) or "" end return table.concat(t, "|") end
        check(text() == "before|between|after", "a chapter whose name has a space; text between comments", text())
        check(#book.toc == 2 and book.toc[1].chap == 1 and book.toc[1].frag == "h1" and book.toc[2].chap == 2,
              "its contents", #book.toc)
        open_chapter(3)
        check(text():find("gone.html", 1, true) ~= nil, "a missing chapter says so", text())
        open_chapter(2)
        state.page = 3
        local function first() return row_text(state.rows[state.pages[state.page].first]) end
        local was, block = first(), place()
        set_size(base_size + 8)
        local pg, row = state.pages[state.page], state.first_row[block]
        check(row <= pg.last and (state.first_row[block + 1] or row) >= pg.first,
              "larger text: the page with the same place", first())
        for _k = 1, 4 do set_size(base_size - 4) set_size(base_size + 4) end
        set_size(base_size - 8)
        check(state.page == 3 and first() == was, "and back, after some more changes", first())
    end
    font_path = "/no/such/font.ttf"
    check(pcall(apply_settings), "a font that is gone: another is taken", faces.reg)
    os.execute("rm -rf " .. base .. " /tmp/epubtest.epub")
    w:close()
    print(ok and "epubreader: all checks passed" or "epubreader: FAILED")
    os.exit(ok and 0 or 1)
end

------------------------------------------------------------------ main
w = assert(gfx.open(WIN_W, WIN_H, _("Reader")))
cfg_setup()                 -- resolve the config dir and load saved settings first
load_faces(base_size)       -- so the chosen family/size apply from the first paint
build_adv(w)

local path = arg and arg[1]
if path == "--test" then self_test() end
if path then
    local okk, err = try_book(path)
    if not okk then state.msg = _("Press  o  to open an EPUB.") .. "   (" .. tostring(err) .. ")" end
else
    state.msg = _("Press  o  to open an EPUB.")
end

w:focus()
draw()

while not state.quit do
    local e = w:wait()
    if e.type == "close" then
        state.quit = true
    elseif state.input then
        input_event(e)
    elseif state.toc then
        toc_event(e)
    elseif state.menu then
        menu_event(e)
    elseif e.type == "key" and e.pressed then
        normal_key(e)
    elseif e.type == "mouse" and e.kind == "press" and e.left then
        mouse_press(e)
    elseif e.type == "mouse" and e.kind == "wheel" and book.arc then
        if e.wheel > 0 then next_page() else prev_page() end   -- the wheel turns pages
    end
    if not state.quit then draw() end
end

save_resume()
w:close()
