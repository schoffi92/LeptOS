-- archives.lua - Archives: look inside zip, tar and gzip files, unpack them
-- (all, or what is selected), open a file from inside one, and pack a
-- folder into a new archive. A Lua app on the gfx module; the work is
-- done by the system's own tools through io.popen (docs/commands.md):
-- unzip and zip, tar, gzip.
--
--   lua archives.lua                          asks for an archive
--   lua archives.lua photos.zip               that one
--   lua archives.lua --pack out.zip path...   pack, then show the new archive
--   lua archives.lua --test                   the boot's self-test (no user)
--
-- The archive is shown as folders, as Files shows a disk: double-click a
-- folder to go in, ".." or Backspace to come back. Keys: Enter  open,
-- Backspace  up, Ctrl+A  select all, Ctrl+E  extract, Ctrl+O  open an
-- archive, Ctrl+N  pack a folder, Esc  close.

local gfx = require "gfx"
local sys = require "sys"
local _ = sys.gettext("archives")

local FILTER = ".zip,.tar,.tgz,.gz"

local args = { ... }

-- ---------------------------------------------------------------------------
-- Paths and command lines
-- ---------------------------------------------------------------------------
local function dirname(p) return p:match("^(.*)/[^/]*$") or "." end
local function basename(p) return p:match("([^/]*)$") end
local function join(dir, name) return (dir == "/" and "" or dir) .. "/" .. name end

local function absolute(p)
    if p:sub(1, 1) == "/" then return p end
    local cwd = os.getenv("PWD") or sys.home() or "/"
    return join(cwd, p)
end

-- A word for sh -c: in single quotes, a quote inside as '\''.
local function q(s) return "'" .. s:gsub("'", "'\\''") .. "'" end

-- Run a command line; its output (stdout and stderr together), and
-- whether it exited 0.
local function run(cmd)
    local p = io.popen(cmd .. " 2>&1")
    if not p then return "", false end
    local out = p:read("a") or ""
    local ok = p:close()
    return out, ok == true
end

local function exists(p)
    local f = io.open(p, "rb")
    if f then f:close() return true end
    return sys.dir(p) ~= nil
end

local function human(bytes)
    if not bytes then return "" end
    if bytes < 1024 then return ("%d B"):format(bytes) end
    if bytes < 1024 * 1024 then return ("%.1f KB"):format(bytes / 1024) end
    if bytes < 1024 * 1024 * 1024 then return ("%.1f MB"):format(bytes / (1024 * 1024)) end
    return ("%.1f GB"):format(bytes / (1024 * 1024 * 1024))
end

-- ---------------------------------------------------------------------------
-- Archives: what kind, the listing, unpacking, packing
-- ---------------------------------------------------------------------------
-- zip, tar (tar.gz too: tar recognises gzip), or gz (one file).
local function kind_of(path)
    local l = path:lower()
    if l:match("%.zip$") then return "zip" end
    if l:match("%.tar$") or l:match("%.tgz$") or l:match("%.tar%.gz$") then return "tar" end
    if l:match("%.gz$") then return "gz" end
    return "tar"                          -- try it: tar says if it is not one
end

-- The entries: { path =, size =, date =, dir = }, or nil and the tool's words.
local function list_archive(path)
    local kind = kind_of(path)
    local entries, other = {}, {}
    if kind == "zip" then
        local out, ok = run("unzip -l " .. q(path))
        for line in out:gmatch("[^\n]+") do
            local size, date, name = line:match("^%s*(%d+)  (%d%d%d%d%-%d%d%-%d%d %d%d:%d%d)   (.+)$")
            if name then
                entries[#entries + 1] = { path = name, size = tonumber(size), date = date }
            elseif not line:match("^Archive:") and not line:match("^%s*Length") and not line:match("^%-%-%-")
                   and not line:match("^%s*%d+%s+%d+ files?$") then
                other[#other + 1] = line
            end
        end
        if not ok then return nil, table.concat(other, "\n") end
    elseif kind == "tar" then
        local out, ok = run("tar tvf " .. q(path))
        for line in out:gmatch("[^\n]+") do
            local mode, size, date, name = line:match("^(%S+) %S+ +(%d+) (%d%d%d%d%-%d%d%-%d%d %d%d:%d%d) (.+)$")
            if name then
                if mode:sub(1, 1) == "l" then name = name:gsub(" %-> .*$", "")
                elseif mode:sub(1, 1) == "h" then name = name:gsub(" link to .*$", "") end
                entries[#entries + 1] = { path = name, size = tonumber(size), date = date,
                                          dir = mode:sub(1, 1) == "d" }
            else
                other[#other + 1] = line
            end
        end
        if not ok then return nil, table.concat(other, "\n") end
    else
        -- a heading, then "compressed uncompressed ratio% name"
        local out, ok = run("gzip -l " .. q(path))
        local size = out:match("%d+%s+(%d+)%s+%-?[%d.]+%%")
        if not ok or not size then return nil, out end
        entries[1] = { path = basename(path):gsub("%.[gG][zZ]$", ""), size = tonumber(size) }
    end
    for _k, e in ipairs(entries) do
        if e.date == "1980-01-01 00:00" then e.date = nil end   -- zip's zero: no time was kept
        if e.path:sub(-1) == "/" then e.dir = true end
        e.raw = e.path                                          -- as the archive has it
        e.path = e.path:gsub("^%./+", ""):gsub("^/+", ""):gsub("/+$", "")
    end
    return entries, kind
end

-- The tree: folder path ("" is the top) -> { folders = {name = true}, files = {entry...} }.
-- Folders an archive only implies (a/b/c.txt without a/ and a/b/) are made.
local function build_tree(entries)
    local tree = { [""] = { folders = {}, files = {} } }
    local function folder(p)
        if tree[p] then return tree[p] end
        local t = { folders = {}, files = {} }
        tree[p] = t
        local parent, name = p:match("^(.*)/([^/]*)$")
        if not parent then parent, name = "", p end
        folder(parent).folders[name] = true
        return t
    end
    for _k, e in ipairs(entries) do
        if e.path ~= "" then
            if e.dir then
                folder(e.path).entry = e
            else
                local parent = e.path:match("^(.*)/[^/]*$") or ""
                local f = folder(parent)
                f.files[#f.files + 1] = e
            end
        end
    end
    return tree
end

-- unzip takes its names as patterns: these characters stand for themselves.
local function plain(s) return (s:gsub("[%*%?%[%]\\]", "\\%0")) end

-- The names a tool takes for what is selected, as the archive spells them
-- ("./a", which is shown as "a"): a file's; for tar a folder's (it takes what
-- is under it), for unzip the pattern folder/*. In lists short enough for a
-- command line each (4096 bytes with the environment, 64 words).
local function tool_names(kind, entries, items, room)
    local lists, now, len = {}, {}, 0
    local function add(name)
        name = " " .. q(name)
        if #now == 40 or (#now > 0 and len + #name > room) then
            lists[#lists + 1] = table.concat(now)
            now, len = {}, 0
        end
        now[#now + 1], len = name, len + #name
    end
    local function form(s) return kind == "zip" and plain(s) or s end
    for _k, it in ipairs(items) do
        local seen = {}
        if not it.dir then
            for _j, e in ipairs(entries) do
                if not e.dir and e.path == it.path and not seen[e.raw] then
                    seen[e.raw] = true
                    add(form(e.raw))
                end
            end
        else                            -- the folder, however its entries spell it
            for _j, e in ipairs(entries) do
                if e.path == it.path or e.path:sub(1, #it.path + 1) == it.path .. "/" then
                    local from = e.raw:find(it.path, 1, true)
                    local head = e.raw:sub(1, from + #it.path - 1)
                    if kind == "zip" then head = plain(head) .. "/*" end
                    if not seen[head] and (kind ~= "zip" or #e.raw > from + #it.path - 1) then
                        seen[head] = true
                        add(head)
                    end
                end
            end
        end
    end
    if #now > 0 then lists[#lists + 1] = table.concat(now) end
    return lists
end

-- Unpack items (nil: all) of the archive into dest. replace: overwrite
-- files that are there (else keep them). true, or false and the words.
local function extract(path, kind, entries, items, dest, replace)
    local cmd
    if kind == "zip" then
        cmd = ("unzip -q %s -d %s -- %s"):format(replace and "-o" or "-n", q(dest), q(path))
    elseif kind == "tar" then
        cmd = ("tar x%sf %s -C %s --"):format(replace and "" or "k", q(path), q(dest))
    else
        local out = join(dest, basename(path):gsub("%.[gG][zZ]$", ""))
        if not replace and exists(out) then return true, "" end
        cmd = ("gzip -dc %s > %s"):format(q(path), q(out))
        items = nil
    end
    if not items then
        local out, ok = run(cmd)
        return ok, out
    end
    local lists = tool_names(kind, entries, items, math.max(300, 2600 - #cmd))
    if #lists == 0 then return false, "" end
    local all, words = true, {}
    for _k, names in ipairs(lists) do
        local out, ok = run(cmd .. names)
        all = all and ok
        if out ~= "" then words[#words + 1] = out end
    end
    return all, table.concat(words)
end

-- How many of the files to be unpacked are already in dest.
local function count_existing(entries, items, dest)
    local n = 0
    local function check(p) if exists(join(dest, p)) then n = n + 1 end end
    for _k, e in ipairs(entries) do
        if not e.dir then
            if not items then check(e.path)
            else
                for _j, it in ipairs(items) do
                    if e.path == it.path or (it.dir and e.path:sub(1, #it.path + 1) == it.path .. "/") then
                        check(e.path)
                        break
                    end
                end
            end
        end
    end
    return n
end

-- Pack paths (all in one folder) into out: .zip, .tar, .tar.gz or .tgz by
-- its name. true, or false and the words.
local function pack(out, paths)
    local dir = dirname(paths[1])
    local names = {}
    for _k, p in ipairs(paths) do names[#names + 1] = q(basename(p)) end
    local l = out:lower()
    local cmd
    if l:match("%.zip$") then
        cmd = ("cd %s && zip -r -q -- %s %s"):format(q(dir), q(out), table.concat(names, " "))
    elseif l:match("%.tar$") then
        cmd = ("tar cf %s -C %s -- %s"):format(q(out), q(dir), table.concat(names, " "))
    elseif l:match("%.tgz$") or l:match("%.tar%.gz$") then
        cmd = ("tar czf %s -C %s -- %s"):format(q(out), q(dir), table.concat(names, " "))
    else
        return false, _("Give the archive a name ending in .zip, .tar.gz, .tgz or .tar")
    end
    local text, ok = run(cmd)
    return ok, text
end

-- ---------------------------------------------------------------------------
-- State
-- ---------------------------------------------------------------------------
local arch, kind                         -- the archive's path, its kind
local entries, tree = {}, nil
local cwd = ""                           -- the folder shown, in the archive
local rows = {}                          -- what is shown: { name, dir, entry, path, size, date, up }
local cursor, top = 1, 0
local sel = {}                           -- row index -> true
local message                            -- the status line's news
local tmpdir                             -- where opened files were unpacked

local win, scale, lh, ROW
local th = gfx.theme()
local W, H, BAR = 0, 0, 0
local buttons = {}
local HEAD                               -- the column headings' height

local function make_rows()
    rows, sel, cursor, top = {}, {}, 1, 0
    if not tree then return end
    local t = tree[cwd] or { folders = {}, files = {} }
    if cwd ~= "" then rows[#rows + 1] = { name = "..", dir = true, up = true } end
    local folders = {}
    for name in pairs(t.folders) do folders[#folders + 1] = name end
    local function by_name(a, b)
        local la, lb = a:lower(), b:lower()
        if la ~= lb then return la < lb end
        return a < b
    end
    table.sort(folders, by_name)
    for _k, name in ipairs(folders) do
        local p = cwd == "" and name or cwd .. "/" .. name
        local e = tree[p] and tree[p].entry
        rows[#rows + 1] = { name = name, dir = true, path = p, date = e and e.date }
    end
    local files = {}
    for _k, e in ipairs(t.files) do files[#files + 1] = e end
    table.sort(files, function(a, b) return by_name(basename(a.path), basename(b.path)) end)
    for _k, e in ipairs(files) do
        rows[#rows + 1] = { name = basename(e.path), path = e.path, size = e.size, date = e.date }
    end
end

local function open_archive(p)
    p = absolute(p)
    local list, k = list_archive(p)
    if not list then
        return false, (k ~= "" and k) or _("not an archive, or damaged")
    end
    arch, kind, entries = p, k, list
    tree, cwd = build_tree(entries), ""
    make_rows()
    local files, total = 0, 0
    for _k, e in ipairs(entries) do
        if not e.dir then files = files + 1; total = total + (e.size or 0) end
    end
    message = (_("%d files, %s unpacked")):format(files, human(total))
    return true
end

local function selected_items()
    local items = {}
    for i, r in ipairs(rows) do
        if sel[i] and not r.up then items[#items + 1] = { path = r.path, dir = r.dir } end
    end
    return items
end

-- ---------------------------------------------------------------------------
-- Drawing
-- ---------------------------------------------------------------------------
local draw                               -- below

local function label_width(s) return win:textwidth(s, scale) end

local function cut_to(s, maxw)
    if label_width(s) <= maxw then return s end
    while #s > 0 and label_width(s .. "...") > maxw do
        s = s:sub(1, (utf8.offset(s, -1) or #s) - 1)
    end
    return s .. "..."
end

local function layout_bar()
    buttons = {}
    local x = 6
    local function add(label, action)
        local w = label_width(label) + 16
        buttons[#buttons + 1] = { x = x, w = w, label = label, action = action }
        x = x + w + 4
    end
    add(_("Open..."), "open")
    add(_("Extract all"), "extract_all")
    add(_("Extract"), "extract")
    add(_("New..."), "new")
    return x
end

local function list_area()
    return 0, HEAD, W, H - BAR - HEAD
end

local function visible() local _x, _y, _w, h = list_area() return math.max(1, h // ROW) end

local function clamp_top()
    top = math.max(0, math.min(top, #rows - visible()))
end

local function show_cursor()
    if cursor < top + 1 then top = cursor - 1 end
    if cursor > top + visible() then top = cursor - visible() end
    clamp_top()
end

function draw(busy)
    W, H = win:size()
    win:fill(0, 0, W, H, th.field or th.window)
    local sizew, datew = label_width("0000.0 MB") + 16, label_width("0000-00-00 00:00") + 16
    local namew = W - sizew - datew - 12

    -- the headings
    win:fill(0, 0, W, HEAD, th.window)
    win:fill(0, HEAD - th.line, W, th.line, th.outline)
    local where = arch and (basename(arch) .. (cwd ~= "" and ("/" .. cwd) or "")) or ""
    win:text(8, (HEAD - lh) // 2, cut_to(_("Name") .. "   " .. where, namew - 16), th.text, scale)
    win:text(8 + namew + sizew - label_width(_("Size")) - 8, (HEAD - lh) // 2, _("Size"), th.text, scale)
    win:text(8 + namew + sizew + 8, (HEAD - lh) // 2, _("Modified"), th.text, scale)

    -- the rows
    local lx, ly, lw, lhh = list_area()
    for k = 1, visible() do
        local i = top + k
        local r = rows[i]
        if not r then break end
        local y = ly + (k - 1) * ROW
        local fg = th.text
        if sel[i] then
            win:fill(0, y, lw, ROW, th.selection)
            fg = th.selection_text
        end
        if i == cursor then
            win:fill(0, y, lw, th.line, th.outline)
            win:fill(0, y + ROW - th.line, lw, th.line, th.outline)
        end
        local box = ROW - 10
        win:fill(8, y + 5, box, box, r.dir and 0xE0A030 or 0xA0A8B0)
        win:text(16 + box, y + (ROW - lh) // 2, cut_to(r.name, namew - box - 16), fg, scale)
        if r.size then
            local s = human(r.size)
            win:text(8 + namew + sizew - label_width(s) - 8, y + (ROW - lh) // 2, s, fg, scale)
        end
        if r.date then win:text(8 + namew + sizew + 8, y + (ROW - lh) // 2, r.date, fg, scale) end
    end
    if not arch then
        local s = busy or _("Open an archive: zip, tar, tar.gz or gz")
        win:text(W // 2 - label_width(s) // 2, ly + lhh // 2 - lh // 2, s, th.text_dim or th.text, scale)
    end

    -- a scroll bar when the rows do not fit
    if #rows > visible() then
        local sx = W - 10
        win:fill(sx, ly, 10, lhh, th.scroll_track)
        local th_h = math.max(20, lhh * visible() // #rows)
        local ty = ly + (lhh - th_h) * top // math.max(1, #rows - visible())
        win:fill(sx + 1, ty, 8, th_h, th.scroll_thumb)
    end

    -- the bar
    local by0 = H - BAR
    win:fill(0, by0, W, BAR, th.window)
    win:fill(0, by0, W, th.line, th.outline)
    local right = layout_bar()
    for _k, b in ipairs(buttons) do
        local by, bh = by0 + 4, BAR - 8
        local enabled = b.action == "open" or b.action == "new" or arch ~= nil
        if b.action == "extract" and #selected_items() == 0 then enabled = false end
        win:fill(b.x, by, b.w, bh, th.outline)
        win:fill(b.x + th.line, by + th.line, b.w - 2 * th.line, bh - 2 * th.line, th.button)
        win:text(b.x + 8, by + (bh - lh) // 2, b.label, enabled and th.button_text or (th.text_dim or th.text), scale)
    end
    local st = cut_to(busy or message or "", W - right - 16)
    win:text(W - 8 - label_width(st), by0 + (BAR - lh) // 2, st, th.text, scale)
    win:show()
end

-- ---------------------------------------------------------------------------
-- Actions
-- ---------------------------------------------------------------------------
local function busy(text) if win then draw(text) end end

local function choose_archive()
    local p = gfx.openfile(FILTER, arch and dirname(arch) or sys.home())
    if not p then return end
    local ok, err = open_archive(p)
    if not ok then gfx.error(("%s:\n%s"):format(basename(p), err)) end
end

-- Unpack the items (nil: all) into a folder the user picks.
local function extract_to(items)
    if not arch then return end
    local dest = gfx.pickfolder(dirname(arch))
    if not dest then return end
    local replace = true
    local n = count_existing(entries, items, dest)
    if n > 0 then
        replace = gfx.message((_("%d of these files are already in %s.\nReplace them?")):format(n, dest),
                              "warning", "yesno")
    end
    busy(_("Extracting..."))
    local ok, out = extract(arch, kind, entries, items, dest, replace)
    if ok then
        message = (_("Extracted to %s")):format(dest)
    else
        message = _("Extracting failed")
        gfx.error((_("Not everything could be extracted:\n%s")):format(out))
    end
end

-- Open a file from inside: unpack it on its own into /tmp, then /bin/open.
local function open_entry(r)
    if not tmpdir then
        tmpdir = ("/tmp/archives-%d-%d"):format(os.time(), math.random(100000, 999999))
        sys.mkdir(tmpdir)
    end
    busy(_("Extracting..."))
    local dest = ("%s/%d"):format(tmpdir, math.random(100000, 999999))
    sys.mkdir(dest)
    local ok, out = extract(arch, kind, entries, { { path = r.path } }, dest, true)
    local file = join(dest, r.path)
    if not ok or not exists(file) then
        gfx.error((_("%s could not be extracted:\n%s")):format(r.name, out))
        return
    end
    os.execute("open " .. q(file))
end

-- Pack a folder the user picks into an archive they name.
local function new_archive()
    local folder = gfx.pickfolder(arch and dirname(arch) or sys.home())
    if not folder or folder == "/" then return end
    local out = gfx.savefile(".zip,.tar.gz,.tgz,.tar", folder .. ".zip")
    if not out then return end
    if not out:lower():match("%.zip$") and not out:lower():match("%.tar$") and not out:lower():match("%.tgz$")
       and not out:lower():match("%.tar%.gz$") then
        out = out .. ".zip"
        -- (a name typed in full, the dialog has asked about)
        if exists(out) and not gfx.confirm((_("%s is already there. Replace it?")):format(basename(out))) then return end
    end
    if exists(out) then os.remove(out) end
    busy(_("Packing..."))
    local ok, text = pack(out, { folder })
    if not ok then
        gfx.error((_("%s could not be made:\n%s")):format(basename(out), text))
        return
    end
    open_archive(out)
end

local function enter(i)
    local r = rows[i]
    if not r then return end
    if r.up then
        cwd = cwd:match("^(.*)/[^/]*$") or ""
        make_rows()
    elseif r.dir then
        cwd = r.path
        make_rows()
    else
        open_entry(r)
    end
end

local function go_up()
    if cwd ~= "" then
        local from = basename(cwd)
        cwd = cwd:match("^(.*)/[^/]*$") or ""
        make_rows()
        for i, r in ipairs(rows) do if r.name == from and r.dir then cursor = i end end
        show_cursor()
    end
end

local function act(a)
    if a == "open" then choose_archive()
    elseif a == "extract_all" and arch then extract_to(nil)
    elseif a == "extract" and arch then
        local items = selected_items()
        if #items > 0 then extract_to(items) end
    elseif a == "new" then new_archive()
    end
end

local function select_only(i)
    sel = {}
    if rows[i] and not rows[i].up then sel[i] = true end
    cursor = i
end

-- true: close
local function on_key(e)
    if not e.pressed then return false end
    local sc, c = e.scancode, e.char
    if e.extended then
        local n = #rows
        if sc == 0x48 then cursor = math.max(1, cursor - 1)
        elseif sc == 0x50 then cursor = math.min(n, cursor + 1)
        elseif sc == 0x49 then cursor = math.max(1, cursor - visible())
        elseif sc == 0x51 then cursor = math.min(n, cursor + visible())
        elseif sc == 0x47 then cursor = 1
        elseif sc == 0x4F then cursor = n
        elseif sc == 0x1C then enter(cursor) return false
        else return false end
        if e.shift then sel[cursor] = rows[cursor] and not rows[cursor].up or nil
        else select_only(cursor) end
        show_cursor()
        return false
    end
    if sc == 0x01 then return true end                      -- Esc
    if sc == 0x1C then enter(cursor) return false end       -- Enter
    if sc == 0x0E then go_up() return false end             -- Backspace
    if e.ctrl then
        local k = c and c:lower()
        if k == "a" or c == "\1" then
            for i, r in ipairs(rows) do if not r.up then sel[i] = true end end
        elseif k == "e" or c == "\5" then act(#selected_items() > 0 and "extract" or "extract_all")
        elseif k == "o" or c == "\15" then act("open")
        elseif k == "n" or c == "\14" then act("new")
        elseif k == "q" or c == "\17" then return true
        end
    end
    return false
end

local last_click = { t = 0, i = 0 }

local function on_mouse(e)
    local lx, ly, lw, lhh = list_area()
    if e.kind == "wheel" then
        top = top + e.wheel * 3
        clamp_top()
        return
    end
    if e.kind ~= "press" or not e.left then return end
    if e.y >= H - BAR then
        for _k, b in ipairs(buttons) do
            if e.x >= b.x and e.x < b.x + b.w then act(b.action) end
        end
        return
    end
    if e.y < ly or e.y >= ly + lhh then return end
    local i = top + (e.y - ly) // ROW + 1
    if not rows[i] then sel = {} return end
    local now = e.time or gfx.clock()
    if last_click.i == i and now - last_click.t < 400 then
        last_click.t = 0
        enter(i)
        return
    end
    last_click = { t = now, i = i }
    if e.ctrl then
        if not rows[i].up then sel[i] = not sel[i] or nil end
        cursor = i
    else
        select_only(i)
    end
end

-- ---------------------------------------------------------------------------
-- The window
-- ---------------------------------------------------------------------------
local function open_window()
    win = assert(gfx.open(640, 440, _("Archives"), { resizable = true }))
    scale, lh = win:uifont()
    BAR = lh + 14
    ROW = lh + 8
    HEAD = lh + 10
    W, H = win:size()
end

local function cleanup()
    if tmpdir then os.execute("rm -rf " .. q(tmpdir)) end
end

-- ---------------------------------------------------------------------------
-- The boot's self-test: pack, list, extract, with each tool
-- ---------------------------------------------------------------------------
local function self_test()
    local ok = true
    local function check(cond, what, got)
        print(("archives: %s %s (got %s)"):format(cond and "PASS" or "FAIL", what, tostring(got)))
        ok = ok and cond
    end
    local function write(p, s) local f = assert(io.open(p, "wb")) f:write(s) f:close() end
    local function read(p) local f = io.open(p, "rb") if not f then return nil end local s = f:read("a") f:close() return s end
    local base = "/tmp/archtest"
    os.execute("rm -rf " .. q(base))
    sys.mkdir(base)
    sys.mkdir(base .. "/src")
    sys.mkdir(base .. "/src/docs")
    sys.mkdir(base .. "/src/docs/deep")
    write(base .. "/src/readme.txt", "hello archive\n")
    write(base .. "/src/docs/it's quoted.txt", "a name with a quote\n")
    write(base .. "/src/docs/deep/big.bin", string.rep("0123456789", 5000))

    for _k, name in ipairs({ "t.zip", "t.tar.gz", "t.tar" }) do
        local out = base .. "/" .. name
        local done, words = pack(out, { base .. "/src" })
        check(done and exists(out), "pack " .. name, words)
        local okk, err = open_archive(out)
        check(okk, "list " .. name, err)
        check(tree and tree["src"] and tree["src/docs/deep"] ~= nil, name .. ": its folders", cwd)
        local n = 0
        for _j, e in ipairs(entries) do if not e.dir then n = n + 1 end end
        check(n == 3, name .. ": three files", n)
        -- into the tree: src, then docs
        cwd = "src" make_rows()
        check(#rows == 3 and rows[1].up and rows[2].name == "docs" and rows[3].name == "readme.txt",
              name .. ": ..,  docs, readme.txt", #rows)
        -- extract all
        local d1 = base .. "/all-" .. name
        sys.mkdir(d1)
        local eok, eout = extract(arch, kind, entries, nil, d1, true)
        check(eok and read(d1 .. "/src/docs/deep/big.bin") == string.rep("0123456789", 5000),
              name .. ": extract all", eout)
        check(count_existing(entries, nil, d1) == 3, name .. ": three files are there now", count_existing(entries, nil, d1))
        -- extract one folder, then one file with a quote in its name
        local d2 = base .. "/some-" .. name
        sys.mkdir(d2)
        eok, eout = extract(arch, kind, entries, { { path = "src/docs", dir = true } }, d2, true)
        check(eok and read(d2 .. "/src/docs/it's quoted.txt") == "a name with a quote\n"
              and read(d2 .. "/src/readme.txt") == nil, name .. ": extract a folder only", eout)
        write(d2 .. "/src/docs/it's quoted.txt", "changed")
        eok = extract(arch, kind, entries, { { path = "src/docs/it's quoted.txt" } }, d2, false)
        check(read(d2 .. "/src/docs/it's quoted.txt") == "changed", name .. ": keep a file that is there", eok)
        eok = extract(arch, kind, entries, { { path = "src/docs/it's quoted.txt" } }, d2, true)
        check(read(d2 .. "/src/docs/it's quoted.txt") == "a name with a quote\n", name .. ": or replace it", eok)
    end

    -- names that look like options, patterns, "./": as they are in the archive
    local odd = base .. "/odd"
    sys.mkdir(odd)
    write(odd .. "/-d.txt", "dash")
    write(odd .. "/a[1].txt", "brackets")
    write(odd .. "/a1.txt", "not asked for")
    sys.mkdir(odd .. "/many")
    for i = 1, 90 do write(("%s/many/a rather long name, to fill the command line %d"):format(odd, i), "x") end
    os.execute("cd " .. q(odd) .. " && tar cf ../odd.tar . && zip -q -r ../odd.zip -- -d.txt 'a[1].txt' a1.txt many")
    for _k, name in ipairs({ "odd.tar", "odd.zip" }) do
        open_archive(base .. "/" .. name)
        local d = base .. "/from-" .. name
        sys.mkdir(d)
        local eok, eout = extract(arch, kind, entries, { { path = "-d.txt" }, { path = "a[1].txt" } }, d, true)
        check(eok and read(d .. "/-d.txt") == "dash" and read(d .. "/a[1].txt") == "brackets"
              and not read(d .. "/a1.txt"), name .. ": names with - and [ ]", eout)
        local many = {}
        for _j, e in ipairs(entries) do if e.path:match("^many/.") then many[#many + 1] = { path = e.path } end end
        eok, eout = extract(arch, kind, entries, many, d, true)
        check(#many == 90 and eok and #(sys.dir(d .. "/many") or {}) >= 90, name .. ": 90 files picked", eout)
        eok = extract(arch, kind, entries, { { path = "gone" } }, d, true)
        check(not eok, name .. ": a name that is not there", eok)
    end

    -- one gzipped file
    write(base .. "/one.txt", string.rep("gzip me ", 1000))
    os.execute("gzip " .. q(base .. "/one.txt"))
    local okk = open_archive(base .. "/one.txt.gz")
    check(okk and kind == "gz" and #rows == 1 and rows[1].name == "one.txt" and rows[1].size == 8000,
          "a .gz: one file, its size", rows[1] and rows[1].size)
    local d3 = base .. "/gz"
    sys.mkdir(d3)
    local eok = extract(arch, kind, entries, nil, d3, true)
    check(eok and read(d3 .. "/one.txt") == string.rep("gzip me ", 1000), "a .gz unpacked", eok)

    -- not an archive
    write(base .. "/junk.zip", "this is not a zip file")
    local bad, err = open_archive(base .. "/junk.zip")
    check(not bad and err and err ~= "", "a damaged zip says why", err)
    local badp = pack(base .. "/x.rar", { base .. "/src" })
    check(not badp, "packing to an unknown kind is refused", badp)

    os.execute("rm -rf " .. q(base))
    print(ok and "archives: all checks passed" or "archives: FAILED")
    os.exit(ok and 0 or 1)
end

-- ---------------------------------------------------------------------------
-- Main
-- ---------------------------------------------------------------------------
math.randomseed(os.time())
if args[1] == "--test" then self_test() end

if args[1] == "--pack" then
    local out = args[2] and absolute(args[2])
    local paths = {}
    for i = 3, #args do paths[#paths + 1] = absolute(args[i]) end
    if not out or #paths == 0 then
        io.stderr:write("usage: archives --pack out.zip path...\n")
        os.exit(2)
    end
    local ok, text = pack(out, paths)
    if not ok then
        gfx.error((_("%s could not be made:\n%s")):format(basename(out), text))
        os.exit(1)
    end
    open_archive(out)
elseif args[1] then
    local ok, err = open_archive(args[1])
    if not ok then gfx.error(("%s:\n%s"):format(basename(args[1]), err)) end
end

open_window()
win:focus()
draw()

while true do
    local e = win:wait()
    if e.type == "close" then break
    elseif e.type == "key" then
        if on_key(e) then break end
    elseif e.type == "mouse" then
        on_mouse(e)
    elseif e.type == "resize" then
        W, H = e.width, e.height
        clamp_top()
    elseif e.type == "look" then
        th = gfx.theme(e.theme)
        scale, lh = win:uifont()
        BAR, ROW, HEAD = lh + 14, lh + 8, lh + 10
    end
    draw()
end
cleanup()
win:close()
