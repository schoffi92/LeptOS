-- main.lua - the Image Viewer: look at pictures, one at a time, and go
-- through the others in their folder. A Lua app on the gfx module, laid out
-- as a structured pack (docs/manifest.md, "Lua apps"): this script at the
-- pack's top, its modules in src/ (view: zoom and pan; folder: the files),
-- found by require because /bin/lua --pack puts src/ on package.path.
--
--   applaunch imageview [picture.jpg | folder]
--   lua --pack /apps/imageview /apps/imageview/main.lua --test folder
--                                     the boot's self-test (no user)
--
-- A picture opens fitted to the window (never enlarged). The wheel zooms
-- where the pointer is; dragging moves a zoomed picture. Shown smaller
-- than it is, a picture is scaled smoothly (img:scale, gfx 1.6), once
-- the zoom has settled; until then quickly, by the nearest pixel.
--
-- Keys: Left/Right, PgUp/PgDn  the previous/next picture (Left/Right move
-- a zoomed one; Ctrl-Left/Right always change picture), Home/End  the
-- first/last, + - zoom, 0 or F  fit, 1  actual size, R / Shift-R  turn
-- right/left, H / V  mirror, S  slideshow, Del  to the Trash, Ctrl-C
-- copy (as it is turned now), Ctrl-O  open, Alt-Enter  properties, F1  the keys, Esc / Q  close. Turning and
-- mirroring are only for looking: the file is not changed.

local gfx = require "gfx"
local sys = require "sys"
local view = require "view"
local folder = require "folder"
local _ = sys.gettext("imageview")

local FILTER = folder.FILTER
local MAX_PIXELS = 50000000              -- what gfx.loadimage may take (a 50 MP photo)
local SLIDE_MS = 4000
local SMOOTH_MS = 150                    -- the zoom settles this long before a smooth redraw
local ZOOM_STEP = 1.25
local BG = 0x1c1c1c                      -- behind the picture: dark, whatever the theme

local args = { ... }
local testing = args[1] == "--test"
if testing then table.remove(args, 1) end

local dirname, basename = folder.dirname, folder.basename
local human = folder.human

-- ---------------------------------------------------------------------------
-- State
-- ---------------------------------------------------------------------------
local files, index = {}, 0               -- the folder's pictures, and which is shown
local img, iw, ih, format                -- the picture, decoded
local load_error                         -- why it could not be shown
local turned, mirrored = 0, false        -- for the status line
local smooth, smooth_scale               -- img:scale'd copy, and at what scale
local smooth_due                         -- gfx.clock() when the smooth copy is due
local slideshow, slide_due = false, 0
local show_help = false

local win, scale, lh
local th = gfx.theme()
local W, H, BAR = 0, 0, 0
local buttons = {}                       -- the bar's: { x, w, label, action }

local function view_size() return W, H - BAR end
local v = view.new(view_size)            -- zoom and pan (src/view.lua)

local function fit_scale() return v:fit_scale() end
local function cur_scale() return v:cur_scale() end
local function clamp_pan() v:clamp() end

local function set_zoom(s, px, py)
    v:set_zoom(s, px, py)
    smooth_due = gfx.clock() + SMOOTH_MS
end

local function fit()
    v:fit()
    smooth_due = gfx.clock()
end

-- ---------------------------------------------------------------------------
-- Loading
-- ---------------------------------------------------------------------------
local draw                               -- below

local function load(i)
    if #files == 0 then return end
    index = ((i - 1) % #files) + 1
    local f = files[index]
    img, smooth, smooth_scale, load_error = nil, nil, nil, nil
    turned, mirrored = 0, false
    collectgarbage()                      -- the last picture's pixels go now, not later
    if win then draw(_("Loading...")) end
    local fh, err = io.open(f.path, "rb")
    local bytes = fh and fh:read("a")
    if fh then fh:close() end
    if not bytes then
        load_error = err or _("cannot be read")
    else
        f.size = #bytes
        local im, w, h, fmt = gfx.loadimage(bytes, MAX_PIXELS)
        if im then
            img, iw, ih, format = im, w, h, fmt
        else
            load_error = w                -- the message
        end
    end
    v:set_image(img and iw, img and ih)
    fit()
end

local function step(by) if #files > 0 then load(index + by) end end

-- Show this path: a picture (with its folder's others) or a folder.
local function open_path(p)
    p = folder.absolute(p)
    local dir, want
    if folder.is_dir(p) then
        dir = p
    else
        dir, want = dirname(p), basename(p)
    end
    files = folder.pictures(dir)
    local at = 1
    for k, f in ipairs(files) do
        if f.name == want then at = k end
    end
    if want and (#files == 0 or files[at].name ~= want) then
        -- not a picture by its name (or a folder we cannot list): show it alone
        table.insert(files, 1, { path = p, name = want })
        at = 1
    end
    if #files == 0 then
        img, load_error = nil, _("No pictures in this folder")
        return
    end
    load(at)
end

local function turn(q)
    if not img then return end
    img:rotate(q)
    iw, ih = img:size()
    v:set_image(iw, ih)
    turned = (turned + q) % 4
    smooth, smooth_scale = nil, nil
    fit()
end

local function mirror(how)
    if not img then return end
    img:flip(how)
    mirrored = not mirrored
    smooth, smooth_scale = nil, nil
    smooth_due = gfx.clock()
end

-- Move file p into the folder dir, beside a namesake there (as Files names
-- them: "x-copy.png"), also from another disk. true, or nil and why.
local function move_into(p, dir)
    local name, used = p:match("([^/]*)$"), {}
    for _k, e in ipairs(sys.dir(dir) or {}) do used[type(e) == "table" and e.name or e] = true end
    local base, ext = name:match("^(.+)(%.[^.]*)$")
    if not base then base, ext = name, "" end
    local new, k = name, 0
    while used[new] do
        k = k + 1
        new = base .. "-copy" .. (k > 1 and k or "") .. ext
    end
    local dst = dir .. "/" .. new
    local ok, err, code = os.rename(p, dst)
    if ok then return true end
    -- Not on the same disk: copy it, then remove it.
    local from = io.open(p, "rb")
    if not from then return nil, err end
    local to, why = io.open(dst, "wb")
    if not to then from:close() return nil, why end
    local good = true
    while good do
        local part, bad = from:read(65536)
        if not part then good, why = not bad, bad break end
        good, why = to:write(part)
    end
    from:close()
    local closed, cerr = to:close()
    if good and closed then
        good, why = os.remove(p)
        if good then return true end
    end
    os.remove(dst)
    return nil, why or cerr or err
end

local function to_trash()
    local f = files[index]
    if not f then return end
    if not gfx.confirm((_("Move %s to the Trash?")):format(f.name)) then return end
    sys.mkdir("/trash")
    local ok, err = move_into(f.path, "/trash")
    if not ok then
        gfx.error((_("%s could not be moved to the Trash:\n%s")):format(f.name, tostring(err)))
        return
    end
    table.remove(files, index)
    if #files == 0 then
        img, load_error = nil, _("No pictures in this folder")
        fit()
    else
        load(math.min(index, #files))
    end
end

-- ---------------------------------------------------------------------------
-- Drawing
-- ---------------------------------------------------------------------------
local function label_width(s) return win:textwidth(s, scale) end

local function layout_bar()
    buttons = {}
    local x = 6
    local function add(label, action, tip)
        local w = label_width(label) + 16
        buttons[#buttons + 1] = { x = x, w = w, label = label, action = action, tip = tip }
        x = x + w + 4
    end
    add("<", "prev")
    add(">", "next")
    x = x + 8
    add("-", "out")
    add("+", "in")
    add(_("Fit"), "fit")
    add("1:1", "actual")
    x = x + 8
    add(_("Turn"), "turn")
    add(_("Slideshow"), "slideshow")
    add(_("Delete"), "delete")
    return x
end

local function cut_to(s, maxw)
    if label_width(s) <= maxw then return s end
    while #s > 0 and label_width(s .. "...") > maxw do
        s = s:sub(1, (utf8.offset(s, -1) or #s) - 1)
    end
    return s .. "..."
end

local function status_text()
    local f = files[index]
    if not f then return "" end
    local parts = { f.name, ("%d/%d"):format(index, #files) }
    if img then
        parts[#parts + 1] = ("%d x %d %s"):format(iw, ih, format or "")
        parts[#parts + 1] = ("%d%%"):format(math.floor(cur_scale() * 100 + 0.5))
    end
    if f.size then parts[#parts + 1] = human(f.size) end
    if turned ~= 0 or mirrored then parts[#parts + 1] = _("(turned)") end
    if slideshow then parts[#parts + 1] = _("slideshow") end
    return table.concat(parts, "  ")
end

local function help_lines()
    return {
        _("Left, Right, PgUp, PgDn: previous / next picture"),
        _("Home, End: first / last"),
        _("Wheel, + and -: zoom; 0 or F: fit; 1: actual size"),
        _("Drag, arrows: move a zoomed picture"),
        _("R, Shift+R: turn right / left; H, V: mirror"),
        _("S: slideshow; Del: move to the Trash"),
        _("Ctrl+C: copy the picture"),
        _("Ctrl+O: open; Alt+Enter: properties; Esc: close"),
    }
end

function draw(message)
    W, H = win:size()
    local vw, vh = view_size()
    win:fill(0, 0, vw, vh, BG)
    if img then
        local s = cur_scale()
        local x, y, dw, dh = v:placement()
        if s < 1 and smooth and smooth_scale == s then
            win:blit(smooth, x, y)
        else
            win:blit(img, x, y, dw, dh)  -- nearest pixel: fast, and right for s >= 1
        end
    end
    local text = message or (not img and load_error and
        (files[index] and (files[index].name .. ": ") or "") .. load_error)
    if text then
        local tw = label_width(text)
        win:fill(vw // 2 - tw // 2 - 12, vh // 2 - lh, tw + 24, lh * 2, 0x000000)
        win:text(vw // 2 - tw // 2, vh // 2 - lh // 2, text, 0xffffff, scale)
    end
    if show_help then
        local lines = help_lines()
        local bw = 0
        for _k, l in ipairs(lines) do bw = math.max(bw, label_width(l)) end
        local bh = #lines * lh + 16
        local bx, by = vw // 2 - bw // 2 - 12, vh // 2 - bh // 2
        win:fill(bx, by, bw + 24, bh, th.window)
        win:fill(bx, by, bw + 24, th.line, th.outline)
        for k, l in ipairs(lines) do win:text(bx + 12, by + 8 + (k - 1) * lh, l, th.text, scale) end
    end

    -- the bar
    win:fill(0, vh, W, BAR, th.window)
    win:fill(0, vh, W, th.line, th.outline)
    local right = layout_bar()
    for _k, b in ipairs(buttons) do
        local by, bh = vh + 4, BAR - 8
        win:fill(b.x, by, b.w, bh, th.outline)
        win:fill(b.x + th.line, by + th.line, b.w - 2 * th.line, bh - 2 * th.line,
                 (b.action == "slideshow" and slideshow) and th.selection or th.button)
        local tc = (b.action == "slideshow" and slideshow) and th.selection_text or th.button_text
        win:text(b.x + 8, by + (bh - lh) // 2, b.label, tc, scale)
    end
    local st = cut_to(status_text(), W - right - 16)
    win:text(W - 8 - label_width(st), vh + (BAR - lh) // 2, st, th.text, scale)
    win:show()
end

-- ---------------------------------------------------------------------------
-- The smooth copy: made once the zoom has settled
-- ---------------------------------------------------------------------------
local function make_smooth()
    smooth_due = nil
    local s = cur_scale()
    if not img or s >= 1 or smooth_scale == s then return false end
    local dw, dh = math.max(1, math.floor(iw * s + 0.5)), math.max(1, math.floor(ih * s + 0.5))
    smooth = nil
    collectgarbage()
    local ok, copy = pcall(img.scale, img, dw, dh)
    if ok then smooth, smooth_scale = copy, s end
    return ok
end

-- ---------------------------------------------------------------------------
-- Actions
-- ---------------------------------------------------------------------------
local function act(a)
    if a == "prev" then step(-1)
    elseif a == "next" then step(1)
    elseif a == "in" then set_zoom(cur_scale() * ZOOM_STEP)
    elseif a == "out" then set_zoom(cur_scale() / ZOOM_STEP)
    elseif a == "fit" then fit()
    elseif a == "actual" then set_zoom(1)
    elseif a == "turn" then turn(1)
    elseif a == "slideshow" then
        slideshow = not slideshow
        slide_due = gfx.clock() + SLIDE_MS
    elseif a == "delete" then to_trash()
    end
end

local function pan(dx, dy) v:pan(dx, dy) end

local function zoomed_beyond() return img and v:beyond() end

-- true: close the viewer
local function on_key(e)
    if not e.pressed then return false end
    local sc, c = e.scancode, e.char
    if show_help then show_help = false; return false end
    if e.extended then
        local arrow = sc == 0x4B and -1 or sc == 0x4D and 1 or nil
        if arrow then
            if zoomed_beyond() and not e.ctrl then pan(arrow * 64, 0) else step(arrow) end
        elseif sc == 0x48 or sc == 0x50 then
            pan(0, sc == 0x48 and -64 or 64)
        elseif sc == 0x49 then step(-1)
        elseif sc == 0x51 then step(1)
        elseif sc == 0x47 then load(1)
        elseif sc == 0x4F then load(#files)
        elseif sc == 0x53 then to_trash()
        elseif sc == 0x1C and e.alt and files[index] then gfx.properties(files[index].path)
        end
        return false
    end
    if sc == 0x01 then                    -- Esc: the slideshow ends, else the viewer
        if slideshow then slideshow = false; return false end
        return true
    end
    if sc == 0x3B then show_help = true; return false end   -- F1
    if sc == 0x1C and e.alt and files[index] then gfx.properties(files[index].path); return false end
    if e.ctrl and (c == "c" or c == "C" or c == "\3") then
        if img then
            local done = img:copy()
            if not done then gfx.error(_("The picture could not be copied: the clipboard holds at most 32 MB.")) end
        end
        return false
    end
    if e.ctrl and (c == "o" or c == "O" or c == "\15") then
        local p = gfx.openfile(FILTER, files[index] and dirname(files[index].path) or sys.home())
        if p then open_path(p) end
        return false
    end
    if c == "q" or c == "Q" then return true end
    if c == "+" or c == "=" then act("in")
    elseif c == "-" then act("out")
    elseif c == "0" or c == "f" or c == "F" then act("fit")
    elseif c == "1" then act("actual")
    elseif c == "r" then turn(1)
    elseif c == "R" then turn(-1)
    elseif c == "h" or c == "H" then mirror("h")
    elseif c == "v" or c == "V" then mirror("v")
    elseif c == "s" or c == "S" then act("slideshow")
    elseif c == " " then step(1)
    elseif sc == 0x0E then step(-1)           -- Backspace
    end
    return false
end

local drag                                -- { x, y } where the left button went down
local last_click = { t = 0, x = 0, y = 0 }

local function on_mouse(e)
    local vw, vh = view_size()
    if e.kind == "wheel" then
        if e.y < vh and img then set_zoom(cur_scale() * ZOOM_STEP ^ -e.wheel, e.x, e.y) end
        return
    end
    if e.kind == "press" and e.left then
        if e.y >= vh then
            for _k, b in ipairs(buttons) do
                if e.x >= b.x and e.x < b.x + b.w then act(b.action) end
            end
            return
        end
        local now = e.time or gfx.clock()
        if now - last_click.t < 400 and math.abs(e.x - last_click.x) < 6 and math.abs(e.y - last_click.y) < 6 then
            -- double-click: actual size here, or back to fit
            if v.zoom then fit() else set_zoom(1, e.x, e.y) end
            last_click.t = 0
            return
        end
        last_click = { t = now, x = e.x, y = e.y }
        drag = { x = e.x, y = e.y }
    elseif e.kind == "move" and drag and e.left then
        pan(drag.x - e.x, drag.y - e.y)
        drag = { x = e.x, y = e.y }
    elseif e.kind == "release" then
        drag = nil
    end
end

-- ---------------------------------------------------------------------------
-- The window
-- ---------------------------------------------------------------------------
local function open_window()
    local sw, sh = gfx.screen()
    local tw, thh = 800, 600
    if img then
        tw = math.max(480, math.min(iw, math.floor(sw * 0.9)))
        thh = math.max(360, math.min(ih, math.floor(sh * 0.85)))
    end
    win = assert(gfx.open(tw, thh + 32, _("Image Viewer"), { resizable = true }))
    scale, lh = win:uifont()
    BAR = lh + 14
    W, H = win:size()
    clamp_pan()
end

-- ---------------------------------------------------------------------------
-- The boot's self-test: the folder's pictures, zoom, turning, smoothing
-- ---------------------------------------------------------------------------
local function self_test(dir)
    local ok = true
    local function check(cond, what, got)
        print(("imageview: %s %s (got %s)"):format(cond and "PASS" or "FAIL", what, tostring(got)))
        ok = ok and cond
    end
    open_path(dir)
    check(#files >= 2, "the folder's pictures are listed", #files)
    open_window()
    check(img ~= nil, "the first picture loads", load_error or (iw .. "x" .. ih))
    local first = files[index].name
    draw()
    local fs = fit_scale()
    check(fs <= 1 and (iw * fs <= W + 1) and (ih * fs <= H - BAR + 1), "it fits the window", fs)
    step(1)
    check(files[index].name ~= first and img ~= nil, "the next picture", files[index].name)
    step(-1)
    check(files[index].name == first, "and back", files[index].name)
    step(-1)
    check(index == #files, "previous of the first is the last", index)
    load(1)
    local w0, h0 = iw, ih
    turn(1)
    check(iw == h0 and ih == w0, "turning swaps the sides", iw .. "x" .. ih)
    turn(-1)
    set_zoom(2, 10, 10)
    check(v.zoom == 2, "zoom to 200%", v.zoom)
    set_zoom(fit_scale() / 2)
    local s = cur_scale()
    check(make_smooth() and smooth and smooth_scale == s, "a smooth copy below 100%", smooth_scale)
    draw()
    fit()
    check(v.zoom == nil, "back to fit", v.zoom)
    -- a folder with nothing to show
    open_path("/etc")
    check(img == nil and load_error ~= nil, "a folder without pictures says so", load_error)
    -- the Trash: beside a namesake
    local d = "/tmp/imgtrash"
    os.execute("rm -rf " .. d .. "; mkdir -p " .. d .. "/t; echo old > " .. d .. "/t/a.png; echo new > " .. d .. "/a.png")
    local moved, err = move_into(d .. "/a.png", d .. "/t")
    local f = io.open(d .. "/t/a-copy.png")
    local old = io.open(d .. "/t/a.png")
    check(moved and f and f:read("l") == "new" and old and old:read("l") == "old", "a namesake in the Trash stays", err)
    if f then f:close() end
    if old then old:close() end
    os.execute("rm -rf " .. d)
    win:close()
    print(ok and "imageview: all checks passed" or "imageview: FAILED")
    os.exit(ok and 0 or 1)
end

-- ---------------------------------------------------------------------------
-- Main
-- ---------------------------------------------------------------------------
if testing then self_test(args[1] or "/apps/tests/share/imgtest") end

if args[1] then
    open_path(args[1])
else
    local p = gfx.openfile(FILTER, sys.home())
    if not p then os.exit(0) end
    open_path(p)
end
open_window()
win:focus()
draw()

while true do
    local wait
    local now = gfx.clock()
    if smooth_due then wait = math.max(1, math.floor(smooth_due - now)) end
    if slideshow then
        local w2 = math.max(1, math.floor(slide_due - now))
        wait = wait and math.min(wait, w2) or w2
    end
    local e = win:wait(wait)
    local redraw = true
    if e.type == "close" then break
    elseif e.type == "key" then
        if on_key(e) then break end
        if not e.pressed then redraw = false end
    elseif e.type == "mouse" then
        if e.kind == "move" and not drag then redraw = false end
        on_mouse(e)
    elseif e.type == "resize" then
        W, H = e.width, e.height
        clamp_pan()
        smooth_due = gfx.clock() + SMOOTH_MS
    elseif e.type == "look" then
        th = gfx.theme(e.theme)
        scale, lh = win:uifont()
        BAR = lh + 14
    elseif e.type == "timeout" then
        redraw = false
    elseif e.type ~= "focus" then
        redraw = false
    end
    now = gfx.clock()
    if slideshow and now >= slide_due then
        step(1)
        slide_due = now + SLIDE_MS
        redraw = true
    end
    if smooth_due and now >= smooth_due then
        if make_smooth() then redraw = true end
    end
    if redraw then draw() end
end
win:close()
