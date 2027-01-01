-- edit.lua - the Text Editor: a full-screen text editor for LeptOS.
--
-- Written in Lua on the `term` module (raw mode, one key at a time, the
-- window size, keys with their modifiers) and ANSI escape sequences, which
-- the terminal understands. Shipped as the edit.lapp pack (type lua-app,
-- "terminal": true): the desktop icon or `applaunch edit [file]` opens it
-- in its own Terminal window, and `edit [file]` in a shell (/bin/edit)
-- runs it in that same terminal.
--
-- Keys (F1 shows them):
--   arrows, Home, End, PgUp, PgDn      move (Ctrl+arrows: by word;
--                                      Ctrl+Home/End: the start/end)
--   Shift with any of those            select;  Ctrl+A  select all
--   Ctrl+C / Ctrl+X / Ctrl+V           copy / cut / paste (without a
--                                      selection: the whole line)
--   Ctrl+Z / Ctrl+Y                    undo / redo
--   Tab / Shift+Tab                    indent / unindent (the selected lines)
--   Ctrl+F, F3 / Shift+F3              find, the next / previous
--   Ctrl+R                             replace (one by one, or all)
--   Ctrl+G                             go to line (or line:column)
--   Ctrl+L                             line numbers on / off
--   Ctrl+S, F12                        save, save as;  Ctrl+O  open
--   Ctrl+P                             print (lp --dialog)
--   Ctrl+Q                             quit (asks again if there are changes)
--
-- Syntax colours for Lua, C, shell, Markdown and JSON, by the file's name.
--
-- Every change goes through replace(): a range of the text becomes other
-- text. The undo list keeps what each one took out and put in, so undo and
-- redo are that replace again, the other way.
--
-- Saving is crash-safe: the text is written to "<file>.part" and then
-- renamed over the real file in one step (sys.savefile; the filesystem does
-- it atomically), so an interrupted save, or a full disk, leaves the old file
-- and never half of the new one. The file keeps its mode and owner.
--
--   lua edit.lua --test      the boot's self-test (no terminal needed)

local term = require("term")
-- The system dialogs (Open, Save As). Optional: without a display the
-- editor still works, it just cannot ask for a name.
local has_gfx, gfx = pcall(require, "gfx")
local has_sys, sys = pcall(require, "sys")   -- sys.home(), the clipboard
-- Its words in the user's language (sys 1.2), else as written.
local _, ngettext = function(s) return s end, function(one, many, n) return n == 1 and one or many end
if has_sys and sys.gettext then _, ngettext = sys.gettext("edit") end

local TAB = 4                       -- tab stops; Tab inserts spaces to the next
local UNDO_MAX = 2000               -- the oldest are forgotten after so many steps of undo

-- ---------------------------------------------------------------------------
-- State
-- ---------------------------------------------------------------------------
local ed = {
    lines = { "" },                 -- the text, one string per line, no "\n"
    cx = 1, cy = 1,                 -- cursor: byte in the line, and line (1-based)
                                    -- cx may be #line + 1 (just past the end)
    ax = nil, ay = nil,             -- the selection's other end (nil: none)
    goal = nil,                     -- the column Up/Down aim for
    rowoff = 0, coloff = 0,         -- top-left of the visible text (lines, cells)
    cols = 80, rows = 25,           -- terminal size (the text has rows - 2)
    filename = nil,
    message = "",                   -- the bottom line
    running = true,
    quit_armed = false,             -- a pending Ctrl+Q on a changed file
    open_armed = false,             -- the same for Ctrl+O
    undo = {}, redo = {},           -- change records (see replace)
    serial = 0,                     -- each record's number
    steps = 0,                      -- how many times Ctrl+Z works: a group counts once
    base = 0,                       -- the number of the last record forgotten
    saved = 0,                      -- the record the file on disk matches
    told = false,                   -- the Terminal knows there is unsaved text
    group = nil,                    -- records made now undo together
    numbers = false,                -- the line-number gutter
    tabs = false,                   -- Tab inserts a real tab (the file has them)
    lang = nil,                     -- syntax colours: "lua", "c", "sh", "md", "json"
    hl = {}, hl_valid = 0,          -- the highlighter's state at each line's start
    find = { text = nil, case = false },
    clip = nil,                     -- what was copied (any length)
    clip_sys = nil,                 -- what we last put on the system clipboard
    help = false,
}

local function textrows() return math.max(1, ed.rows - 2) end    -- status + message lines

-- ---------------------------------------------------------------------------
-- Characters and cells
-- ---------------------------------------------------------------------------
-- Text is UTF-8: a character is 1-4 bytes and takes one cell, a tab up to
-- the next stop. ed.cx is a byte position (always a character's first
-- byte). Plain loops, not the utf8 library: a file with stray bytes must
-- not raise an error.
local function is_tail(line, i)        -- a continuation byte?
    local b = line:byte(i)
    return b ~= nil and b >= 0x80 and b < 0xC0
end
local function next_char(line, i)      -- the byte after the character at i
    i = i + 1
    while is_tail(line, i) do i = i + 1 end
    return i
end
local function prev_char(line, i)      -- the character before byte i
    i = i - 1
    while i > 1 and is_tail(line, i) do i = i - 1 end
    return i
end
local function cell_of(line, i)        -- the screen column (0-based) of byte i
    local c, k = 0, 1
    while k < i and k <= #line do
        if line:byte(k) == 9 then c = c + TAB - c % TAB else c = c + 1 end
        k = next_char(line, k)
    end
    return c
end
local function byte_at(line, col)      -- the character at screen column col (or the end)
    local c, k = 0, 1
    while k <= #line do
        local w = line:byte(k) == 9 and TAB - c % TAB or 1
        if c + w > col then return k end
        c = c + w
        k = next_char(line, k)
    end
    return #line + 1
end
local function width(str) return cell_of(str, #str + 1) end
local function cut(str, n)             -- the first n cells of a string without tabs
    local k = 1
    for _ = 1, n do
        if k > #str then break end
        k = next_char(str, k)
    end
    return str:sub(1, k - 1)
end

-- ---------------------------------------------------------------------------
-- Positions and text
-- ---------------------------------------------------------------------------
local function before(y1, x1, y2, x2) return y1 < y2 or (y1 == y2 and x1 < x2) end

-- The selection as (y1, x1, y2, x2), start first; nil when there is none.
local function selection()
    if not ed.ay then return nil end
    if ed.ay == ed.cy and ed.ax == ed.cx then return nil end
    if before(ed.ay, ed.ax, ed.cy, ed.cx) then return ed.ay, ed.ax, ed.cy, ed.cx end
    return ed.cy, ed.cx, ed.ay, ed.ax
end

local function get_text(y1, x1, y2, x2)
    if y1 == y2 then return ed.lines[y1]:sub(x1, x2 - 1) end
    local parts = { ed.lines[y1]:sub(x1) }
    for y = y1 + 1, y2 - 1 do parts[#parts + 1] = ed.lines[y] end
    parts[#parts + 1] = ed.lines[y2]:sub(1, x2 - 1)
    return table.concat(parts, "\n")
end

-- Where text ends when it is put at (y, x).
local function end_of(y, x, text)
    local last = text:match("([^\n]*)$")
    local nl = select(2, text:gsub("\n", ""))
    if nl == 0 then return y, x + #text end
    return y + nl, #last + 1
end

-- The one change: the text from (y1, x1) up to (y2, x2) becomes `text`.
-- Returns where the new text ends. No undo record: see change().
local function raw_replace(y1, x1, y2, x2, text)
    local head = ed.lines[y1]:sub(1, x1 - 1)
    local tail = ed.lines[y2]:sub(x2)
    local new = {}
    for piece in (text .. "\n"):gmatch("([^\n]*)\n") do new[#new + 1] = piece end
    new[1] = head .. new[1]
    new[#new] = new[#new] .. tail
    -- swap lines y1..y2 for the new ones
    local old_n, new_n = y2 - y1 + 1, #new
    if new_n == old_n then
        for k = 1, new_n do ed.lines[y1 + k - 1] = new[k] end
    else
        local n = #ed.lines
        table.move(ed.lines, y2 + 1, n, y1 + new_n)        -- overlapping is fine
        for k = 1, new_n do ed.lines[y1 + k - 1] = new[k] end
        if new_n < old_n then
            for k = n, n - (old_n - new_n) + 1, -1 do ed.lines[k] = nil end
        end
    end
    ed.hl_valid = math.min(ed.hl_valid, y1 - 1)
    return end_of(y1, x1, text)
end

local function at_change() return ed.undo[#ed.undo] and ed.undo[#ed.undo].id or ed.base end
local function dirty() return at_change() ~= ed.saved end

-- Forget the oldest step of undo, whole: half a Replace All cannot be undone.
local function forget_oldest()
    local k, n = 1, #ed.undo
    while ed.undo[1].group and k < n and ed.undo[k + 1].group == ed.undo[1].group do k = k + 1 end
    ed.base = ed.undo[k].id
    table.move(ed.undo, k + 1, n, 1)
    for i = n - k + 1, n do ed.undo[i] = nil end
    ed.steps = ed.steps - 1
end

-- A change the user made: done, and kept for undo. `typing`: one
-- character typed, which joins the record before it while the user types
-- on (a word at a time comes back on undo).
local function change(y1, x1, y2, x2, text, typing)
    local removed = get_text(y1, x1, y2, x2)
    local cy0, cx0 = ed.cy, ed.cx
    local ey, ex = raw_replace(y1, x1, y2, x2, text)
    ed.cy, ed.cx, ed.ax, ed.ay, ed.goal = ey, ex, nil, nil, nil
    ed.redo = {}
    local last = ed.undo[#ed.undo]
    if typing and last and last.typing and last.id ~= ed.saved and removed == "" and not text:match("%s")
       and last.removed == "" then
        local ly, lx = end_of(last.y, last.x, last.inserted)
        if ly == y1 and lx == x1 then
            last.inserted = last.inserted .. text
            last.after = { ey, ex }
            return ey, ex
        end
    end
    ed.serial = ed.serial + 1
    ed.undo[#ed.undo + 1] = { id = ed.serial, y = y1, x = x1, removed = removed, inserted = text,
                              before = { cy0, cx0 }, after = { ey, ex }, typing = typing, group = ed.group }
    if not ed.group or not last or last.group ~= ed.group then ed.steps = ed.steps + 1 end
    if ed.steps > UNDO_MAX then forget_oldest() end
    return ey, ex
end

local function undo_one(from, to, forward)
    local r = table.remove(from)
    if not r then return nil end
    if forward then
        local y2, x2 = end_of(r.y, r.x, r.removed)
        raw_replace(r.y, r.x, y2, x2, r.inserted)
        ed.cy, ed.cx = r.after[1], r.after[2]
    else
        local y2, x2 = end_of(r.y, r.x, r.inserted)
        raw_replace(r.y, r.x, y2, x2, r.removed)
        ed.cy, ed.cx = r.before[1], r.before[2]
    end
    to[#to + 1] = r
    return r
end

-- Undo (or redo) the last change, and all of its group (a Replace All).
local function undo(forward)
    local from, to = ed.undo, ed.redo
    if forward then from, to = ed.redo, ed.undo end
    local r = undo_one(from, to, forward)
    if not r then
        ed.message = forward and _("Nothing to redo") or _("Nothing to undo")
        return
    end
    while r.group and from[#from] and from[#from].group == r.group do undo_one(from, to, forward) end
    ed.steps = ed.steps + (forward and 1 or -1)
    ed.ax, ed.ay, ed.goal = nil, nil, nil
    ed.cy = math.min(ed.cy, #ed.lines)
    ed.cx = math.min(ed.cx, #ed.lines[ed.cy] + 1)
end

-- Put text where the cursor is, over the selection if there is one.
local function insert(text, typing)
    local y1, x1, y2, x2 = selection()
    if not y1 then y1, x1, y2, x2 = ed.cy, ed.cx, ed.cy, ed.cx end
    change(y1, x1, y2, x2, text, typing and y1 == y2 and x1 == x2)
end

local function delete_selection()
    local y1, x1, y2, x2 = selection()
    if not y1 then return false end
    change(y1, x1, y2, x2, "")
    return true
end

-- ---------------------------------------------------------------------------
-- Loading and saving
-- ---------------------------------------------------------------------------
local LANGS = { lua = "lua", c = "c", h = "c", cc = "c", cpp = "c", hpp = "c", sh = "sh", bash = "sh",
                md = "md", markdown = "md", json = "json" }

local function language_of(name, first_line)
    local ext = name and name:match("%.([^./]+)$")
    if ext and LANGS[ext:lower()] then return LANGS[ext:lower()] end
    if first_line and first_line:match("^#!.*sh%s*$") then return "sh" end
    if first_line and first_line:match("^#!.*lua") then return "lua" end
    return nil
end

local function set_text(lines)
    ed.lines = #lines > 0 and lines or { "" }
    ed.cx, ed.cy, ed.ax, ed.ay, ed.goal, ed.rowoff, ed.coloff = 1, 1, nil, nil, nil, 0, 0
    ed.undo, ed.redo, ed.saved, ed.base, ed.steps = {}, {}, 0, 0, 0
    ed.hl, ed.hl_valid = {}, 0
    ed.tabs = false
    for _k, l in ipairs(ed.lines) do
        if l:sub(1, 1) == "\t" then ed.tabs = true break end
    end
end

local function load_file(name)
    local f, err, code = io.open(name, "rb")
    if not f and code ~= 2 then             -- there, but not for us: not a new file
        ed.message = _("Cannot open: ") .. tostring(err)
        return
    end
    local body
    if f then
        body, err = f:read("a")
        f:close()
        if not body then                    -- a folder, or a disk error: not an empty file
            ed.message = _("Cannot open: ") .. name .. ": " .. tostring(err)
            return
        end
    end
    ed.filename = name
    if not f then
        set_text({ "" })
        ed.lang = language_of(name)
        ed.message = _("New file")
        return
    end
    local lines = {}
    for line in (body:gsub("\r\n", "\n") .. (body:sub(-1) == "\n" and "" or "\n")):gmatch("([^\n]*)\n") do
        lines[#lines + 1] = line
    end
    set_text(lines)
    ed.lang = language_of(name, ed.lines[1])
    ed.message = string.format(ngettext("%q, %d line", "%q, %d lines", #ed.lines), name, #ed.lines)
end

local function save_file(as)
    if not ed.filename or as then
        -- The file's own name is offered, or one in the user's home.
        local start = ed.filename or (has_sys and sys.home() and sys.home() .. "/" .. _("untitled") .. ".txt") or nil
        if start and has_sys and start:sub(1, 1) ~= "/" then start = sys.home() .. "/" .. start:match("[^/]*$") end
        local name = has_gfx and gfx.savefile("*", start) or nil
        if not name then
            ed.message = has_gfx and _("Not saved") or _("No file name")
            return false
        end
        ed.filename = name
        ed.lang = language_of(name, ed.lines[1])
        ed.hl_valid = 0
    end
    local body = table.concat(ed.lines, "\n") .. "\n"
    -- The real file is the old one until this returns, the new one after --
    -- never a mix of the two; a failure leaves the old one.
    local ok, err = sys.savefile(ed.filename, body)
    if not ok then
        ed.message = _("Cannot save: ") .. tostring(err)
        return false
    end
    ed.saved = at_change()
    ed.message = string.format(ngettext("Wrote %d byte to %s", "Wrote %d bytes to %s", #body), #body, ed.filename)
    return true
end

-- ---------------------------------------------------------------------------
-- Syntax colours
-- ---------------------------------------------------------------------------
-- highlight(line, state) -> spans, state after: spans are { from, to, colour }
-- byte ranges; the state carries what continues onto the next line (a C
-- block comment, a Lua long string, a Markdown code fence).
local C_KEYWORDS = {}
for w in ([[auto break case char const continue default do double else enum extern float for goto if
    inline int long register restrict return short signed sizeof static struct switch typedef union
    unsigned void volatile while bool true false NULL size_t ssize_t uint8_t uint16_t uint32_t uint64_t
    int8_t int16_t int32_t int64_t uintptr_t intptr_t]]):gmatch("%S+") do C_KEYWORDS[w] = true end
local LUA_KEYWORDS = {}
for w in ([[and break do else elseif end false for function goto if in local nil not or repeat return
    then true until while]]):gmatch("%S+") do LUA_KEYWORDS[w] = true end
local SH_KEYWORDS = {}
for w in ([[if then else elif fi for while until do done case esac in function return local export
    readonly shift break continue exit set unset trap eval exec cd echo test read]]):gmatch("%S+") do
    SH_KEYWORDS[w] = true
end

local COLOUR = {
    keyword = "96", string = "92", number = "93", comment = "90", pre = "95", heading = "1;97",
    code = "33", key = "36", var = "95", mark = "96",
}

local function hl_lua(line, state)
    local spans, i, n = {}, 1, #line
    local function add(a, b, kind) spans[#spans + 1] = { a, b, COLOUR[kind] } end
    if state then                                   -- inside a long comment or string
        local kind, eq = state:match("^(%a+):(%d+)$")
        local close = "]" .. string.rep("=", tonumber(eq)) .. "]"
        local e = line:find(close, 1, true)
        if not e then add(1, n, kind) return spans, state end
        add(1, e + #close - 1, kind)
        i = e + #close
    end
    while i <= n do
        local c = line:sub(i, i)
        if line:sub(i, i + 1) == "--" then
            local eq = line:match("^%[(=*)%[", i + 2)
            if eq then
                local close = "]" .. eq .. "]"
                local e = line:find(close, i + 4 + #eq, true)
                if not e then add(i, n, "comment") return spans, "comment:" .. #eq end
                add(i, e + #close - 1, "comment")
                i = e + #close
            else
                add(i, n, "comment")
                return spans, nil
            end
        elseif c == "[" and line:match("^%[=*%[", i) then
            local eq = line:match("^%[(=*)%[", i)
            local close = "]" .. eq .. "]"
            local e = line:find(close, i + 2 + #eq, true)
            if not e then add(i, n, "string") return spans, "string:" .. #eq end
            add(i, e + #close - 1, "string")
            i = e + #close
        elseif c == '"' or c == "'" then
            local j = i + 1
            while j <= n and line:sub(j, j) ~= c do
                if line:sub(j, j) == "\\" then j = j + 1 end
                j = j + 1
            end
            add(i, math.min(j, n), "string")
            i = j + 1
        elseif c:match("%d") and not line:sub(i - 1, i - 1):match("[%w_]") then
            local num = line:match("^0[xX]%x+", i) or line:match("^%d+%.?%d*[eE]?[-+]?%d*", i)
            add(i, i + #num - 1, "number")
            i = i + #num
        elseif c:match("[%a_]") then
            local word = line:match("^[%w_]+", i)
            if LUA_KEYWORDS[word] then add(i, i + #word - 1, "keyword") end
            i = i + #word
        else
            i = i + 1
        end
    end
    return spans, nil
end

local function hl_c(line, state)
    local spans, i, n = {}, 1, #line
    local function add(a, b, kind) spans[#spans + 1] = { a, b, COLOUR[kind] } end
    if state == "comment" then
        local e = line:find("*/", 1, true)
        if not e then add(1, n, "comment") return spans, "comment" end
        add(1, e + 1, "comment")
        i = e + 2
    elseif line:match("^%s*#") then
        local s = line:find("#", 1, true)
        local word = line:match("^#%s*%a+", s) or "#"
        add(s, s + #word - 1, "pre")
        i = s + #word
    end
    while i <= n do
        local c = line:sub(i, i)
        local two = line:sub(i, i + 1)
        if two == "//" then
            add(i, n, "comment")
            return spans, nil
        elseif two == "/*" then
            local e = line:find("*/", i + 2, true)
            if not e then add(i, n, "comment") return spans, "comment" end
            add(i, e + 1, "comment")
            i = e + 2
        elseif c == '"' or c == "'" then
            local j = i + 1
            while j <= n and line:sub(j, j) ~= c do
                if line:sub(j, j) == "\\" then j = j + 1 end
                j = j + 1
            end
            add(i, math.min(j, n), "string")
            i = j + 1
        elseif c:match("%d") and not line:sub(i - 1, i - 1):match("[%w_]") then
            local num = line:match("^0[xX]%x+[uUlL]*", i) or line:match("^%d+%.?%d*[eE]?[-+]?%d*[uUlLfF]*", i)
            add(i, i + #num - 1, "number")
            i = i + #num
        elseif c:match("[%a_]") then
            local word = line:match("^[%w_]+", i)
            if C_KEYWORDS[word] then add(i, i + #word - 1, "keyword") end
            i = i + #word
        else
            i = i + 1
        end
    end
    return spans, nil
end

local function hl_sh(line, state)
    local spans, i, n = {}, 1, #line
    local function add(a, b, kind) spans[#spans + 1] = { a, b, COLOUR[kind] } end
    local word_start = true
    while i <= n do
        local c = line:sub(i, i)
        if c == "#" and word_start then
            add(i, n, "comment")
            break
        elseif c == "'" then
            local e = line:find("'", i + 1, true) or n
            add(i, e, "string")
            i = e + 1
        elseif c == '"' then
            local j = i + 1
            while j <= n and line:sub(j, j) ~= '"' do
                if line:sub(j, j) == "\\" then j = j + 1 end
                j = j + 1
            end
            add(i, math.min(j, n), "string")
            i = j + 1
        elseif c == "$" then
            local v = line:match("^%$%b{}", i) or line:match("^%$[%w_]+", i) or line:match("^%$[%?#@%*%$!%-]", i) or "$"
            add(i, i + #v - 1, "var")
            i = i + #v
        elseif c:match("[%a_]") and word_start then
            local word = line:match("^[%w_]+", i)
            local after = line:sub(i + #word, i + #word)
            if SH_KEYWORDS[word] and (after == "" or after:match("[%s;]")) then add(i, i + #word - 1, "keyword") end
            i = i + #word
        else
            i = i + 1
        end
        word_start = c:match("[%s;|&()]") ~= nil
    end
    return spans, nil
end

local function hl_md(line, state)
    local spans, n = {}, #line
    local function add(a, b, kind) spans[#spans + 1] = { a, b, COLOUR[kind] } end
    if line:match("^%s*```") or line:match("^%s*~~~") then
        add(1, n, "code")
        return spans, (state ~= "fence") and "fence" or nil
    end
    if state == "fence" then add(1, n, "code") return spans, state end
    if line:match("^#+%s") then add(1, n, "heading") return spans, nil end
    local bullet = line:match("^%s*[-*+]%s") or line:match("^%s*%d+[.)]%s")
    if bullet then add(1, #bullet, "mark") end
    if line:match("^%s*>") then add(1, n, "comment") return spans, nil end
    local i = 1
    while i <= n do
        local s, e = line:find("`[^`]*`", i)
        if not s then break end
        add(s, e, "code")
        i = e + 1
    end
    for s, e in line:gmatch("()%b[]%b()()") do add(s, e - 1, "key") end
    return spans, nil
end

local function hl_json(line, state)
    local spans, i, n = {}, 1, #line
    local function add(a, b, kind) spans[#spans + 1] = { a, b, COLOUR[kind] } end
    while i <= n do
        local c = line:sub(i, i)
        if c == '"' then
            local j = i + 1
            while j <= n and line:sub(j, j) ~= '"' do
                if line:sub(j, j) == "\\" then j = j + 1 end
                j = j + 1
            end
            local is_key = line:match("^%s*:", j + 1) ~= nil
            add(i, math.min(j, n), is_key and "key" or "string")
            i = j + 1
        elseif c:match("[-%d]") then
            local num = line:match("^-?%d+%.?%d*[eE]?[-+]?%d*", i) or c
            add(i, i + #num - 1, "number")
            i = i + #num
        elseif c:match("%a") then
            local word = line:match("^%a+", i)
            if word == "true" or word == "false" or word == "null" then add(i, i + #word - 1, "keyword") end
            i = i + #word
        else
            i = i + 1
        end
    end
    return spans, nil
end

local HIGHLIGHT = { lua = hl_lua, c = hl_c, sh = hl_sh, md = hl_md, json = hl_json }

-- The spans of line y, working out the states of the lines above it first.
local function spans_of(y)
    local fn = HIGHLIGHT[ed.lang]
    if not fn then return {} end
    for k = ed.hl_valid + 1, y do
        local _s, after = fn(ed.lines[k], ed.hl[k])
        ed.hl[k + 1] = after
        ed.hl_valid = k
    end
    local spans = fn(ed.lines[y], ed.hl[y])
    table.sort(spans, function(a, b) return a[1] < b[1] end)
    return spans
end

-- ---------------------------------------------------------------------------
-- Drawing
-- ---------------------------------------------------------------------------
local function gutter()
    if not ed.numbers then return 0 end
    return #tostring(#ed.lines) + 1
end
local function textcols() return math.max(1, ed.cols - gutter()) end

-- Keep the cursor on screen by scrolling the window to it.
local function scroll()
    if ed.cy < ed.rowoff + 1 then ed.rowoff = ed.cy - 1 end
    if ed.cy > ed.rowoff + textrows() then ed.rowoff = ed.cy - textrows() end
    local c = cell_of(ed.lines[ed.cy], ed.cx)
    if c < ed.coloff then ed.coloff = c end
    if c >= ed.coloff + textcols() then ed.coloff = c - textcols() + 1 end
end

-- One line on screen: its cells from coloff on, coloured, the selection
-- (bytes s1 up to s2 of it) in inverse.
local function render_line(y, s1, s2)
    local line = ed.lines[y]
    local spans = spans_of(y)
    local out, cur = {}, nil
    local col, k, sp = 0, 1, 1
    local last = ed.coloff + textcols()
    while k <= #line and col < last do
        local nk = next_char(line, k)
        while spans[sp] and spans[sp][2] < k do sp = sp + 1 end
        local colour = (spans[sp] and spans[sp][1] <= k) and spans[sp][3] or "39"
        if s1 and k >= s1 and k < s2 then colour = "7" end
        local ch = line:sub(k, nk - 1)
        local w = 1
        if ch == "\t" then w = TAB - col % TAB; ch = " "
        elseif ch:byte() < 32 or ch:byte() == 127 then ch = "?" end     -- not for the terminal to obey
        for _ = 1, w do
            if col >= ed.coloff and col < last then
                if colour ~= cur then out[#out + 1] = "\27[0;" .. colour .. "m"; cur = colour end
                out[#out + 1] = ch
            end
            col = col + 1
        end
        k = nk
    end
    -- a selection going on past the line's end shows as one cell
    if s1 and s2 > #line + 1 and col >= ed.coloff and col < last then
        out[#out + 1] = "\27[0;7m "
        cur = "7"
    end
    if cur then out[#out + 1] = "\27[0m" end
    return table.concat(out)
end

local function help_lines()
    return {
        _("Text Editor keys"),
        "",
        _("Arrows, Home, End, PgUp, PgDn   move;  Ctrl: by word, to the start or end"),
        _("Shift + a move                  select;  Ctrl+A  select all"),
        _("Ctrl+C, Ctrl+X, Ctrl+V          copy, cut, paste (no selection: the line)"),
        _("Ctrl+Z, Ctrl+Y                  undo, redo"),
        _("Tab, Shift+Tab                  indent, unindent"),
        _("Ctrl+F, F3, Shift+F3            find, next, previous"),
        _("Ctrl+R                          replace"),
        _("Ctrl+G                          go to a line"),
        _("Ctrl+L                          line numbers"),
        _("Ctrl+S, F12, Ctrl+O             save, save as, open"),
        _("Ctrl+P                          print"),
        _("Ctrl+Q                          quit"),
        "",
        _("Press any key."),
    }
end

local prompt                            -- the question being asked (below)

local function refresh()
    local cols, rows = term.size()
    if cols and cols > 0 then ed.cols, ed.rows = cols, rows end
    scroll()
    local b = { "\27[?25l\27[H" }        -- hide cursor, go to the top-left
    local y1, x1, y2, x2 = selection()
    local g = gutter()

    if ed.help then
        local lines = help_lines()
        for sy = 1, textrows() do
            b[#b + 1] = cut(lines[sy] or "", ed.cols) .. "\27[K\r\n"
        end
    else
        for sy = 1, textrows() do
            local y = ed.rowoff + sy
            if g > 0 then
                local num = ed.lines[y] and tostring(y) or ""
                b[#b + 1] = "\27[90m" .. string.rep(" ", g - 1 - #num) .. num .. " \27[39m"
            end
            if ed.lines[y] then
                local s1, s2
                if y1 and y >= y1 and y <= y2 then
                    s1 = y == y1 and x1 or 1
                    s2 = y == y2 and x2 or math.huge
                end
                b[#b + 1] = render_line(y, s1, s2)
            else
                b[#b + 1] = "\27[90m~\27[39m"   -- past the end: a dim tilde
            end
            b[#b + 1] = "\27[K\r\n"             -- clear to the edge, next row
        end
    end

    -- Status bar (inverse): name, changed, the language, the position.
    local name = ed.filename or _("[no name]")
    local left = string.format(" %s%s", name, dirty() and " *" or "")
    local right = string.format("%s  %s %d:%d  %d ", ed.lang or "", _("Ln"), ed.cy,
                                cell_of(ed.lines[ed.cy], ed.cx) + 1, #ed.lines)
    local pad = ed.cols - width(left) - width(right)
    if pad < 1 then
        left = cut(left, math.max(0, ed.cols - width(right) - 1))
        pad = math.max(1, ed.cols - width(left) - width(right))
    end
    b[#b + 1] = "\27[7m" .. left .. string.rep(" ", pad) .. right .. "\27[m\r\n"

    -- The message line, or a question.
    if prompt then
        b[#b + 1] = "\27[K\27[1m" .. prompt.label .. "\27[m" .. prompt.text
        b[#b + 1] = string.format("\27[%d;%dH\27[?25h", ed.rows,
                                  math.min(ed.cols, width(prompt.label) + cell_of(prompt.text, prompt.pos) + 1))
    else
        b[#b + 1] = "\27[K" .. cut(ed.message, ed.cols)
        if not ed.help then
            b[#b + 1] = string.format("\27[%d;%dH\27[?25h", ed.cy - ed.rowoff,
                                      g + cell_of(ed.lines[ed.cy], ed.cx) - ed.coloff + 1)
        end
    end
    -- With unsaved text, the Terminal asks before its window is closed.
    if dirty() ~= ed.told then
        ed.told = dirty()
        b[#b + 1] = ed.told and "\27[?2028h" or "\27[?2028l"
    end
    io.write(table.concat(b))
    io.flush()
end

-- ---------------------------------------------------------------------------
-- Questions on the message line
-- ---------------------------------------------------------------------------
-- ask(label, initial [, keys]) -> the text, or nil for Escape. keys: extra
-- key names -> function(p) for the question (Ctrl+T: match case).
local function ask(label, initial, keys)
    prompt = { label = label, text = initial or "", pos = #(initial or "") + 1 }
    local answer
    while true do
        refresh()
        local key, bytes = term.readkey()
        if key == nil then ed.running = false break end
        local p = prompt
        if key == "enter" then answer = p.text break
        elseif key == "escape" or key == "ctrl-q" then break
        elseif keys and keys[key] then keys[key](p)
        elseif key == "left" then if p.pos > 1 then p.pos = prev_char(p.text, p.pos) end
        elseif key == "right" then if p.pos <= #p.text then p.pos = next_char(p.text, p.pos) end
        elseif key == "home" then p.pos = 1
        elseif key == "end" then p.pos = #p.text + 1
        elseif key == "backspace" then
            if p.pos > 1 then
                local q = prev_char(p.text, p.pos)
                p.text = p.text:sub(1, q - 1) .. p.text:sub(p.pos)
                p.pos = q
            end
        elseif key == "delete" then
            if p.pos <= #p.text then p.text = p.text:sub(1, p.pos - 1) .. p.text:sub(next_char(p.text, p.pos)) end
        elseif key == "ctrl-v" then
            local t = (has_sys and sys.clipboard and sys.clipboard()) or ed.clip or ""
            t = t:match("^[^\n]*")
            p.text = p.text:sub(1, p.pos - 1) .. t .. p.text:sub(p.pos)
            p.pos = p.pos + #t
        elseif key == bytes and bytes:byte(1) >= 32 then
            p.text = p.text:sub(1, p.pos - 1) .. bytes .. p.text:sub(p.pos)
            p.pos = p.pos + #bytes
        end
    end
    prompt = nil
    return answer
end

-- ---------------------------------------------------------------------------
-- Moving
-- ---------------------------------------------------------------------------
local function is_word(ch) return ch ~= "" and (ch:match("[%w_]") ~= nil or ch:byte(1) >= 0x80) end

local function word_left(y, x)
    local line = ed.lines[y]
    if x == 1 then
        if y == 1 then return y, x end
        return y - 1, #ed.lines[y - 1] + 1
    end
    local k = x
    while k > 1 and not is_word(line:sub(prev_char(line, k), prev_char(line, k))) do k = prev_char(line, k) end
    while k > 1 and is_word(line:sub(prev_char(line, k), prev_char(line, k))) do k = prev_char(line, k) end
    return y, k
end

local function word_right(y, x)
    local line = ed.lines[y]
    if x > #line then
        if y == #ed.lines then return y, x end
        return y + 1, 1
    end
    local k = x
    while k <= #line and is_word(line:sub(k, k)) do k = next_char(line, k) end
    while k <= #line and not is_word(line:sub(k, k)) do k = next_char(line, k) end
    return y, k
end

-- Move the cursor by a key name without modifiers ("up", "word-left", ...).
local function move(what)
    local line = ed.lines[ed.cy]
    local keep_goal = false
    if what == "left" then
        if ed.cx > 1 then ed.cx = prev_char(line, ed.cx)
        elseif ed.cy > 1 then ed.cy = ed.cy - 1; ed.cx = #ed.lines[ed.cy] + 1 end
    elseif what == "right" then
        if ed.cx <= #line then ed.cx = next_char(line, ed.cx)
        elseif ed.cy < #ed.lines then ed.cy = ed.cy + 1; ed.cx = 1 end
    elseif what == "up" or what == "down" or what == "pageup" or what == "pagedown" then
        ed.goal = ed.goal or cell_of(line, ed.cx)
        local step = (what == "up" or what == "down") and 1 or textrows()
        local y = ed.cy + ((what == "up" or what == "pageup") and -step or step)
        y = math.max(1, math.min(#ed.lines, y))
        if what == "pageup" then ed.rowoff = math.max(0, ed.rowoff - step) end
        if what == "pagedown" then ed.rowoff = math.min(math.max(0, #ed.lines - textrows()), ed.rowoff + step) end
        ed.cy = y
        ed.cx = byte_at(ed.lines[y], ed.goal)
        keep_goal = true
    elseif what == "home" then
        -- the first non-blank, then the very start
        local first = (line:find("%S") or #line + 1)
        ed.cx = (ed.cx == first) and 1 or first
    elseif what == "end" then ed.cx = #line + 1
    elseif what == "doc-home" then ed.cy, ed.cx = 1, 1
    elseif what == "doc-end" then ed.cy = #ed.lines; ed.cx = #ed.lines[ed.cy] + 1
    elseif what == "word-left" then ed.cy, ed.cx = word_left(ed.cy, ed.cx)
    elseif what == "word-right" then ed.cy, ed.cx = word_right(ed.cy, ed.cx)
    end
    if not keep_goal then ed.goal = nil end
end

local MOVES = {
    left = "left", right = "right", up = "up", down = "down", home = "home", ["end"] = "end",
    pageup = "pageup", pagedown = "pagedown",
    ["ctrl-left"] = "word-left", ["ctrl-right"] = "word-right",
    ["ctrl-home"] = "doc-home", ["ctrl-end"] = "doc-end",
}

-- ---------------------------------------------------------------------------
-- Clipboard
-- ---------------------------------------------------------------------------
-- Ours holds any length; the system's up to 4096 bytes, so what is not
-- longer also pastes into other programs, and theirs into us. True when the
-- system's has it too.
local function to_clipboard(text, whole_line)
    ed.clip, ed.clip_line = text, whole_line
    if has_sys and sys.setclipboard and sys.setclipboard(text) then
        ed.clip_sys = text
        return true
    end
    -- What is there now is older than ours: only another one counts as new.
    ed.clip_sys = has_sys and sys.clipboard and sys.clipboard() or nil
    return false
end

local function from_clipboard()
    if has_sys and sys.clipboard then
        local t = sys.clipboard()
        if t and t ~= ed.clip_sys then return t end      -- someone else copied since
    end
    return ed.clip
end

local function copy(and_cut)
    local y1, x1, y2, x2 = selection()
    if not y1 then                                       -- the whole line
        y1, x1 = ed.cy, 1
        if ed.cy < #ed.lines then y2, x2 = ed.cy + 1, 1 else y2, x2 = ed.cy, #ed.lines[ed.cy] + 1 end
    end
    local whole = not selection()
    local text = get_text(y1, x1, y2, x2)
    if whole and y2 == y1 then text = text .. "\n" end  -- the last line: a line all the same
    local shared = to_clipboard(text, whole)
    if and_cut then change(y1, x1, y2, x2, "") end
    local n = select(2, text:gsub("\n", "")) + ((text:sub(-1) == "\n") and 0 or 1)
    ed.message = string.format(and_cut and ngettext("Cut %d line", "Cut %d lines", n)
                               or ngettext("Copied %d line", "Copied %d lines", n), n)
    if not shared and #text > 4096 then
        ed.message = ed.message .. _(" (too long for other programs)")
    end
end

local function paste()
    local text = from_clipboard()
    if not text or text == "" then ed.message = _("The clipboard is empty") return end
    if ed.clip_line and text == ed.clip and not selection() then
        -- a line copied whole goes in above this one, whatever the column
        local cx = ed.cx
        change(ed.cy, 1, ed.cy, 1, text)
        ed.cx = math.min(cx, #ed.lines[ed.cy] + 1)
        return
    end
    insert((text:gsub("\r\n", "\n")))
end

-- ---------------------------------------------------------------------------
-- Indenting
-- ---------------------------------------------------------------------------
local function indent_unit() return ed.tabs and "\t" or string.rep(" ", TAB) end

-- Tab with lines selected, Shift+Tab: each line in or out by one step, as
-- one change (undone together).
local function indent_lines(out)
    local y1, _x1, y2, x2 = selection()
    if not y1 then y1, y2, x2 = ed.cy, ed.cy, 2 end
    if y2 > y1 and x2 == 1 then y2 = y2 - 1 end          -- a selection ending at a line's start
    local ay, ax, cy, cx = ed.ay, ed.ax, ed.cy, ed.cx
    ed.serial = ed.serial + 1
    ed.group = ed.serial
    for y = y1, y2 do
        local line = ed.lines[y]
        if out then
            local lead = line:match("^\t") or line:match("^" .. string.rep(" ?", TAB)) or ""
            if #lead > 0 then
                change(y, 1, y, #lead + 1, "")
                if y == cy then cx = math.max(1, cx - #lead) end
                if y == ay then ax = math.max(1, ax - #lead) end
            end
        elseif line ~= "" then
            change(y, 1, y, 1, indent_unit())
            if y == cy then cx = cx + #indent_unit() end
            if y == ay then ax = ax + #indent_unit() end
        end
    end
    ed.group = nil
    ed.cy, ed.cx, ed.ay, ed.ax = cy, math.min(cx, #ed.lines[cy] + 1), ay, ay and math.min(ax, #ed.lines[ay] + 1)
end

local function tab()
    local y1, _x1, y2 = selection()
    if y1 and y2 > y1 then indent_lines(false) return end
    if ed.tabs then insert("\t", true) return end
    local spaces = TAB - cell_of(ed.lines[ed.cy], ed.cx) % TAB
    insert(string.rep(" ", spaces))
end

local function newline()
    local indent = ed.lines[ed.cy]:match("^[ \t]*")      -- the line's indent goes on
    if ed.cx <= #indent then indent = indent:sub(1, ed.cx - 1) end
    insert("\n" .. indent)
end

-- ---------------------------------------------------------------------------
-- Find, replace, go to
-- ---------------------------------------------------------------------------
-- The next match of the find text from (y, x) on (or back), round the end;
-- its start and end, or nil.
local function search(text, case, y, x, backward)
    if not text or text == "" then return nil end
    local needle = case and text or text:lower()
    local n = #ed.lines
    for step = 0, n do
        local yy
        if backward then yy = ((y - 1 - step) % n) + 1 else yy = ((y - 1 + step) % n) + 1 end
        local line = case and ed.lines[yy] or ed.lines[yy]:lower()
        if backward then
            local limit = (step == 0) and x - 1 or #line
            local best
            local s = line:find(needle, 1, true)
            while s and s + #needle - 1 <= limit do
                best = s
                s = line:find(needle, s + 1, true)
            end
            if step == n and yy == y then best = nil end
            if best then return yy, best, best + #needle end
        else
            local from = (step == 0) and x or 1
            local s = line:find(needle, from, true)
            if s and not (step == n and s >= x) then return yy, s, s + #needle end
        end
    end
    return nil
end

local function find_next(backward)
    local f = ed.find
    if not f.text or f.text == "" then ed.message = _("Nothing to find: Ctrl+F") return false end
    local y, x = ed.cy, ed.cx
    local sy1, sx1 = selection()
    if backward and sy1 then y, x = sy1, sx1 end
    local my, mx, mend = search(f.text, f.case, y, x, backward)
    if not my then
        ed.message = string.format(_("%q not found"), f.text)
        return false
    end
    ed.ay, ed.ax, ed.cy, ed.cx, ed.goal = my, mx, my, mend, nil
    ed.message = ""
    return true
end

local function case_label() return ed.find.case and _("[match case]") or _("[any case]") end

local function find_prompt(label)
    local initial = ed.find.text or ""
    local y1, x1, y2, x2 = selection()
    if y1 and y1 == y2 then initial = get_text(y1, x1, y2, x2) end
    local keys = {
        ["ctrl-t"] = function(p)
            ed.find.case = not ed.find.case
            p.label = label .. " " .. case_label() .. ": "
        end,
    }
    return ask(label .. " " .. case_label() .. ": ", initial, keys)
end

local function find()
    local text = find_prompt(_("Find (Ctrl+T case)"))
    if not text or text == "" then ed.message = "" return end
    ed.find.text = text
    local y1, x1 = selection()
    if y1 then ed.cy, ed.cx = y1, x1 end                 -- from the selection's start
    ed.ax, ed.ay = nil, nil
    find_next(false)
end

-- Replace every match at once (one undo); how many.
local function replace_all(text, with, case)
    local count, y, x = 0, 1, 1
    ed.serial = ed.serial + 1
    ed.group = ed.serial
    while true do
        local my, mx, mend = search(text, case, y, x, false)
        if not my or (my < y) or (my == y and mx < x) then break end     -- went round
        change(my, mx, my, mend, with)
        count = count + 1
        y, x = ed.cy, ed.cx
        if count > 1000000 then break end
    end
    ed.group = nil
    return count
end

local function replace()
    local text = find_prompt(_("Replace (Ctrl+T case)"))
    if not text or text == "" then ed.message = "" return end
    ed.find.text = text
    local with = ask(string.format(_("Replace %q with: "), text), "")
    if not with then ed.message = "" return end
    local y1, x1 = selection()
    if y1 then ed.cy, ed.cx = y1, x1 end
    ed.ax, ed.ay = nil, nil
    local count = 0
    local first_y, first_x
    while find_next(false) do
        local sy, sx = selection()
        if first_y and sy == first_y and sx == first_x then break end   -- round to the first again
        first_y, first_x = first_y or sy, first_x or sx
        local a = ask(_("Replace this one? (y)es, (n)o, (a)ll, (q)uit: "), "")
        a = a and a:lower() or "q"
        if a == "y" or a == "" then
            local sy1, sx1, sy2, sx2 = selection()
            change(sy1, sx1, sy2, sx2, with)
            count = count + 1
            if sy1 == first_y and sx1 == first_x then first_y = nil end
        elseif a == "a" then
            count = count + replace_all(text, with, ed.find.case)
            break
        elseif a ~= "n" then
            break
        end
    end
    ed.ax, ed.ay = nil, nil
    ed.message = string.format(ngettext("Replaced %d time", "Replaced %d times", count), count)
end

-- "12" or "12:5" -> the line and byte to go to, or nil.
local function go_target(a)
    local l, c = a:match("^%s*(%d+)%s*[:,]?%s*(%d*)%s*$")
    if not l then return nil end
    local y = math.max(1, math.min(#ed.lines, tonumber(l)))
    return y, (c ~= "" and tonumber(c) > 0) and byte_at(ed.lines[y], tonumber(c) - 1) or 1
end

local function go_to()
    local a = ask(_("Go to line (or line:column): "), "")
    if not a then ed.message = "" return end
    local y, x = go_target(a)
    if not y then ed.message = _("A line number, please") return end
    ed.cy, ed.cx = y, x
    ed.ax, ed.ay, ed.goal = nil, nil, nil
    ed.rowoff = math.max(0, ed.cy - textrows() // 2)
    ed.message = ""
end

-- The text goes to /bin/lp, which asks (which printer, which pages) in a
-- window and prints it: no file is needed, and nothing has to be saved.
local function print_text()
    if not has_gfx then ed.message = _("No display: cannot print from here") return end
    local title = (ed.filename or _("New file")):match("[^/]*$")
    local p = io.popen("lp --dialog -t '" .. title:gsub("'", "'\\''") .. "' - >/dev/null 2>&1", "w")
    if not p then ed.message = _("Could not start /bin/lp") return end
    p:write(table.concat(ed.lines, "\n"), "\n")
    if not p:close() then ed.message = _("It was not printed") end
end

local function open_file()
    if not has_gfx then ed.message = _("No display: cannot ask for a file") return end
    if dirty() and not ed.open_armed then
        ed.open_armed = true
        ed.message = _("Unsaved changes! Press Ctrl+O again to open another file.")
        return
    end
    local start = ed.filename and ed.filename:match("^(.*)/[^/]*$") or (has_sys and sys.home() or nil)
    local name = gfx.openfile("*", start)
    if name then load_file(name) end
end

-- ---------------------------------------------------------------------------
-- Keys
-- ---------------------------------------------------------------------------
local function handle(key, bytes)
    if ed.help then ed.help = false return end
    -- Any other key disarms a pending quit or open.
    if key ~= "ctrl-q" then ed.quit_armed = false end
    if key ~= "ctrl-o" then ed.open_armed = false end

    local plain = key:gsub("shift%-", "")     -- "ctrl-shift-left" moves as "ctrl-left"
    local shifted = plain ~= key
    if MOVES[plain] then
        if shifted then
            if not ed.ay then ed.ay, ed.ax = ed.cy, ed.cx end
        elseif selection() and (plain == "left" or plain == "right") then
            -- Left/Right with a selection: to its start or end
            local y1, x1, y2, x2 = selection()
            if plain == "left" then ed.cy, ed.cx = y1, x1 else ed.cy, ed.cx = y2, x2 end
            ed.ay, ed.ax, ed.goal = nil, nil, nil
            return
        else
            ed.ay, ed.ax = nil, nil
        end
        move(MOVES[plain])
        return
    end

    if key == "ctrl-q" then
        if dirty() and not ed.quit_armed then
            ed.quit_armed = true
            ed.message = _("Unsaved changes! Press Ctrl+Q again to quit.")
        else
            ed.running = false
        end
    elseif key == "ctrl-p" then print_text()
    elseif key == "ctrl-s" then save_file(false)
    elseif key == "f12" then save_file(true)
    elseif key == "ctrl-o" then open_file()
    elseif key == "ctrl-z" then undo(false)
    elseif key == "ctrl-y" then undo(true)
    elseif key == "ctrl-c" then copy(false)
    elseif key == "ctrl-x" then copy(true)
    elseif key == "ctrl-v" then paste()
    elseif key == "ctrl-a" then
        ed.ay, ed.ax = 1, 1
        ed.cy = #ed.lines
        ed.cx = #ed.lines[ed.cy] + 1
    elseif key == "ctrl-f" then find()
    elseif key == "f3" then find_next(false)
    elseif key == "shift-f3" then find_next(true)
    elseif key == "ctrl-r" then replace()
    elseif key == "ctrl-g" then go_to()
    elseif key == "ctrl-l" then ed.numbers = not ed.numbers
    elseif key == "f1" then ed.help = true
    elseif key == "escape" then ed.ay, ed.ax, ed.message = nil, nil, ""
    elseif key == "enter" then newline()
    elseif key == "tab" then tab()
    elseif key == "shift-tab" then indent_lines(true)
    elseif key == "backspace" then
        if not delete_selection() then
            if ed.cx > 1 then change(ed.cy, prev_char(ed.lines[ed.cy], ed.cx), ed.cy, ed.cx, "")
            elseif ed.cy > 1 then change(ed.cy - 1, #ed.lines[ed.cy - 1] + 1, ed.cy, 1, "") end
        end
    elseif key == "delete" then
        if not delete_selection() then
            local line = ed.lines[ed.cy]
            if ed.cx <= #line then change(ed.cy, ed.cx, ed.cy, next_char(line, ed.cx), "")
            elseif ed.cy < #ed.lines then change(ed.cy, ed.cx, ed.cy + 1, 1, "") end
        end
    elseif key == bytes and bytes:byte(1) >= 32 then
        insert(bytes, true)          -- a printable character (its UTF-8 bytes)
    end
    -- anything else ("unknown", other ctrl-keys) is ignored
end

-- ---------------------------------------------------------------------------
-- The boot's self-test: the text, undo, find, replace, colours, keys
-- ---------------------------------------------------------------------------
local function self_test()
    local ok = true
    local function check(cond, what, got)
        print(("edit: %s %s (got %s)"):format(cond and "PASS" or "FAIL", what, tostring(got)))
        ok = ok and cond
    end
    local function text() return table.concat(ed.lines, "\n") end
    local function type_text(s) for ch in s:gmatch("[%z\1-\127\194-\244][\128-\191]*") do
        if ch == "\n" then handle("enter", "\r") else handle(ch, ch) end end end
    has_gfx, has_sys = false, has_sys                   -- no dialogs in a test

    set_text({ "" })
    type_text("hello world")
    check(text() == "hello world", "typing", text())
    handle("enter", "\r")
    type_text("  indented")
    handle("enter", "\r")
    check(ed.lines[3] == "  " and ed.cx == 3, "Enter keeps the indent", ed.lines[3])
    type_text("ő€x")
    check(ed.lines[3] == "  ő€x" and cell_of(ed.lines[3], ed.cx) == 5, "UTF-8: cells, not bytes", cell_of(ed.lines[3], ed.cx))
    handle("backspace", "\127")
    handle("backspace", "\127")
    check(ed.lines[3] == "  ő", "Backspace takes a whole character", ed.lines[3])

    -- undo and redo
    undo(false) undo(false)
    check(ed.lines[3] == "  ő€x", "undo the two backspaces", ed.lines[3])
    undo(false)
    check(ed.lines[3] == "  ", "undo the typing, a word at once", ed.lines[3])
    undo(true)
    check(ed.lines[3] == "  ő€x", "redo it", ed.lines[3])
    for _k = 1, 20 do undo(false) end
    check(text() == "" and #ed.lines == 1, "undo all the way back", text())
    for _k = 1, 20 do undo(true) end
    check(text() == "hello world\n  indented\n  ő", "and redo it all", text())

    -- selection, copy, cut, paste
    ed.cy, ed.cx = 1, 1
    for _k = 1, 5 do handle("shift-right", "") end
    check(get_text(selection()) == "hello", "Shift+Right selects", get_text(selection()))
    handle("ctrl-c", "\3")
    handle("end", "")
    handle("ctrl-v", "\22")
    check(ed.lines[1] == "hello worldhello", "paste", ed.lines[1])
    ed.cy, ed.cx = 1, 1
    handle("shift-down", "")
    handle("shift-down", "")
    handle("ctrl-x", "\24")
    check(text() == "  ő" and ed.clip == "hello worldhello\n  indented\n", "cut two lines", text())
    handle("ctrl-z", "\26")
    check(text() == "hello worldhello\n  indented\n  ő", "undo the cut", text())
    ed.cy, ed.cx = 2, 3
    handle("ctrl-c", "\3")
    check(ed.clip == "  indented\n", "Ctrl+C without a selection: the line", ed.clip)
    handle("ctrl-v", "\22")
    check(text() == "hello worldhello\n  indented\n  indented\n  ő" and ed.cy == 3 and ed.cx == 3,
          "and it pastes in as a line", text())
    handle("ctrl-z", "\26")
    handle("ctrl-a", "\1")
    type_text("x")
    check(text() == "x", "typing over a selection replaces it", text())
    handle("ctrl-z", "\26")

    -- words and the document's ends
    set_text({ "local function name(a, b)", "end" })
    ed.cy, ed.cx = 1, 1
    handle("ctrl-right", "") handle("ctrl-right", "")
    check(ed.cx == 16, "Ctrl+Right: by word", ed.cx)
    handle("ctrl-left", "")
    check(ed.cx == 7, "Ctrl+Left: back a word", ed.cx)
    handle("ctrl-end", "")
    check(ed.cy == 2 and ed.cx == 4, "Ctrl+End", ed.cy .. ":" .. ed.cx)

    -- indenting
    set_text({ "a", "b", "c" })
    ed.ay, ed.ax, ed.cy, ed.cx = 1, 1, 3, 2
    handle("tab", "\t")
    check(text() == "    a\n    b\n    c", "Tab indents the selected lines", text())
    handle("shift-tab", "")
    check(text() == "a\nb\nc", "Shift+Tab takes it back", text())
    handle("ctrl-z", "\26")
    check(text() == "    a\n    b\n    c", "one undo for all the lines", text())

    -- tabs on screen
    check(cell_of("\tx", 2) == TAB and byte_at("\tx", 2) == 1 and byte_at("\tx", TAB) == 2, "a tab is cells to the stop",
          cell_of("\tx", 2))

    -- find and replace
    set_text({ "one two One", "two one", "three" })
    ed.find = { text = "one", case = false }
    ed.cy, ed.cx = 1, 1
    find_next(false)
    check(ed.ay == 1 and ed.ax == 1 and ed.cx == 4, "find the first", ed.ax)
    find_next(false)
    check(ed.ay == 1 and ed.ax == 9, "the next, any case", ed.ax)
    find_next(false)
    check(ed.ay == 2 and ed.ax == 5, "on the next line", ed.ay .. ":" .. ed.ax)
    find_next(false)
    check(ed.ay == 1 and ed.ax == 1, "round to the top", ed.ay .. ":" .. ed.ax)
    find_next(true)
    check(ed.ay == 2 and ed.ax == 5, "Shift+F3: back round the top", ed.ay .. ":" .. ed.ax)
    ed.find.case = true
    ed.cy, ed.cx, ed.ay, ed.ax = 1, 2, nil, nil
    find_next(false)
    check(ed.ay == 2 and ed.ax == 5, "match case skips One", ed.ay .. ":" .. ed.ax)
    local n = replace_all("one", "1", false)
    check(n == 3 and text() == "1 two 1\ntwo 1\nthree", "replace all", text())
    undo(false)
    check(text() == "one two One\ntwo one\nthree", "one undo for replace all", text())
    n = replace_all("o", "oo", true)
    check(n == 4 and text() == "oone twoo One\ntwoo oone\nthree", "replace with what contains it", text())
    ed.find = { text = "zzz", case = false }
    check(not find_next(false), "not found", ed.message)

    -- go to
    set_text({ "a", "bb", "c\tc" })
    local gy, gx = go_target("3:5")
    check(gy == 3 and gx == 3, "go to 3:5 (a tab is cells)", tostring(gy) .. ":" .. tostring(gx))
    gy = go_target("99")
    check(gy == 3 and go_target("x") == nil, "past the end: the last line; not a number: no", gy)

    -- colours
    ed.lang = "lua"
    local sp, st = hl_lua('local s = "x" -- note', nil)
    check(#sp == 3 and sp[1][3] == COLOUR.keyword and sp[2][3] == COLOUR.string and sp[3][3] == COLOUR.comment,
          "Lua: keyword, string, comment", #sp)
    sp, st = hl_lua("x = [==[ long", nil)
    check(st == "string:2", "Lua: a long string goes on", st)
    sp, st = hl_lua("still ]==] y", st)
    check(st == nil and sp[1][2] == 10, "and ends", sp[1][2])
    sp, st = hl_c("int x = 0x1F; /* begin", nil)
    check(st == "comment" and sp[1][3] == COLOUR.keyword and sp[2][3] == COLOUR.number, "C: a block comment goes on", st)
    sp, st = hl_c("#include <stdio.h>", nil)
    check(sp[1][3] == COLOUR.pre, "C: the preprocessor", sp[1][3])
    sp = hl_sh('if [ "$x" = 1 ]; then echo $HOME # done', nil)
    local kinds = {}
    for _k, s in ipairs(sp) do kinds[#kinds + 1] = s[3] end
    check(kinds[1] == COLOUR.keyword and kinds[#kinds] == COLOUR.comment, "shell: keywords, $vars, a comment",
          table.concat(kinds, ","))
    sp, st = hl_md("```lua", nil)
    check(st == "fence", "Markdown: a code fence", st)
    sp, st = hl_md("```", st)
    check(st == nil, "and its end", st)
    sp = hl_json('  "name": "LeptOS", "n": 2, "ok": true', nil)
    check(#sp == 6 and sp[1][3] == COLOUR.key and sp[2][3] == COLOUR.string, "JSON: keys and values", #sp)
    check(language_of("x.H") == "c" and language_of("run", "#!/bin/sh") == "sh" and language_of("a.txt") == nil,
          "the language by the name", language_of("x.H"))

    -- a file: load, save, crash-safe
    local path = "/tmp/edit-test.txt"
    local f = io.open(path, "wb") f:write("first\r\nsecond\n") f:close()
    load_file(path)
    check(#ed.lines == 2 and ed.lines[1] == "first" and not dirty(), "load (CRLF too)", #ed.lines)
    handle("end", "")
    type_text("!")
    check(dirty(), "a change marks it", dirty())
    check(save_file(false) and not dirty(), "save", ed.message)
    f = io.open(path, "rb")
    local body = f:read("a")
    f:close()
    check(body == "first!\nsecond\n", "what was saved", body)
    undo(false)
    check(dirty(), "undo past the save: changed again", dirty())
    undo(true)
    check(not dirty(), "redo back to it: not", dirty())

    -- the file stays what it was, and a save that fails loses nothing
    os.execute("chmod 750 " .. path .. "; ln -sf " .. path .. " " .. path .. ".link")
    load_file(path .. ".link")
    type_text("x")
    save_file(false)
    local p = io.popen("stat -c %a " .. path .. "; test -L " .. path .. ".link && echo link")
    local said = p:read("a"):gsub("%s+", " ")
    p:close()
    f = io.open(path, "rb")
    body = f:read("a")
    f:close()
    check(said == "750 link " and body == "xfirst!\nsecond\n", "saving keeps the mode, and a link a link", said)
    type_text("y")
    ed.filename = "/tmp/edit-no-such-folder/x"
    check(not save_file(false) and dirty(), "a save that fails: still changed", ed.message)
    os.remove(path .. ".link")
    os.remove(path)
    load_file("/tmp")
    check(ed.lines[1] == "xyfirst!", "a folder does not open as an empty text", ed.message)

    -- more changes than undo remembers
    set_text({ ("a"):rep(3000) })
    check(replace_all("a", "b", true) == 3000 and dirty(), "3000 replaced at once", #ed.undo)
    undo(false)
    check(ed.lines[1] == ("a"):rep(3000) and not dirty(), "one undo takes them all back", dirty())
    for _k = 1, UNDO_MAX + 5 do handle("enter", "\r") end
    for _k = 1, UNDO_MAX + 5 do undo(false) end
    check(#ed.lines == 6 and dirty(), "undone as far as it goes: not the file, so changed", #ed.lines)

    -- longer than the system clipboard holds
    if has_sys and sys.setclipboard("older") then
        set_text({ ("z"):rep(5000) })
        handle("ctrl-a", "\1")
        handle("ctrl-x", "\24")
        handle("ctrl-v", "\22")
        check(#ed.lines[1] == 5000, "a long cut comes back, not older text", #ed.lines[1])
    end

    -- the keys, as the terminal sends them (term 1.1)
    local probe = [[local t = require "term" local o = {} while true do local k = t.readkey() if not k then break end o[#o + 1] = k end print(table.concat(o, " "))]]
    local p = io.popen("printf '\\033[1;2A\\033OP\\033[15;5~\\033[Z\\033[1;6D\\033[3~x' | lua -e " .. "'" .. probe .. "'")
    local keys = p and p:read("a") or ""
    if p then p:close() end
    check(keys:match("^shift%-up f1 ctrl%-f5 shift%-tab ctrl%-shift%-left delete x") ~= nil, "term.readkey names the keys", keys)

    print(ok and "edit: all checks passed" or "edit: FAILED")
    os.exit(ok and 0 or 1)
end

-- ---------------------------------------------------------------------------
-- Main
-- ---------------------------------------------------------------------------
local function main()
    if not term.isatty() then
        io.stderr:write("edit: needs a terminal\n")
        return 1
    end
    local name = arg[1]
    if name then load_file(name) end
    if name and not ed.filename then        -- it could not be read
        io.stderr:write("edit: " .. ed.message .. "\n")
        return 1
    end
    if not name then ed.message = _("New file. F1 keys, Ctrl+S save, Ctrl+Q quit.") end

    term.raw()
    if term.keys then term.keys(true) end    -- Shift+arrows, F-keys (term 1.1)
    while ed.running do
        refresh()
        local key, bytes = term.readkey()
        if key == nil then break end    -- the terminal went away
        if key ~= "f1" and not ed.help then ed.message = (key == "ctrl-q" or key == "ctrl-o") and ed.message or "" end
        handle(key, bytes)
    end
    term.restore()
    io.write("\27[?2028l\27[0m\27[2J\27[H")       -- leave a clean screen
    io.flush()
    return 0
end

if arg[1] == "--test" then self_test() end

local ok, err = pcall(main)
term.restore()                          -- make sure, even on an error
if not ok then
    io.write("\27[?2028l\27[0m\27[2J\27[H")
    io.flush()
    io.stderr:write("edit: " .. tostring(err) .. "\n")
    os.exit(1)
end
