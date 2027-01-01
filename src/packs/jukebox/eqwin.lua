-- eqwin.lua - the jukebox's equalizer window. jukebox.lua loads it with
-- dofile (it sits beside it) and calls it with what the window needs from
-- the player; it returns the window's handle:
--
--   local EQW = dofile(DIR .. "/eqwin.lua")(J)
--   EQW.toggle()  EQW.show()  EQW.hide()   open and close it
--   EQW.event(e)  its events      EQW.draw()  when EQW.dirty
--   EQW.win       the window while it is open
--
-- J: gfx, audio, _ (gettext), eqs (the settings: on, gains, pre, auto,
-- preset, shown), PAD, frame, inside (the player's drawing helpers),
-- theme() and font() (the player's current ones), place() (the player's
-- x, y: the window opens to its left), apply() (the settings into the
-- stream's filter), preamp() (the preamp in effect), key(e) (a key for
-- the player), config_dir and make_config_dir() (~/.config/jukebox).
--
-- The window: On, Auto (the preamp follows the largest boost) and Reset
-- above; the dB scale, the preamp's slider, and the 10 bands' sliders with
-- the response drawn over them; the names below; the presets at the
-- bottom: < and > step through them (each applied at once), Save as and
-- Delete for the user's own. Keys: Left/Right or Tab choose a slider,
-- Up/Down 1 dB, Home 0 dB, PgUp/PgDn the presets, O on/off, A Auto; the
-- others go to the player (Space, S, N, P, E ...).
--
-- The user's presets are in ~/.config/jukebox/eq.presets, one a line: the
-- 10 gains, the preamp, Auto (1 or 0), then the name:
--     5 4 3 1 -1 -1 1 3 4 5 0 1 My rock

return function(J)
    local gfx, audio, _ = J.gfx, J.audio, J._
    local eqs = J.eqs
    local PAD, frame, inside = J.PAD, J.frame, J.inside
    local BANDS = #eqs.gains
    local MAX = 12                  -- dB, up and down
    local NAMES = { "31", "62", "125", "250", "500", "1k", "2k", "4k", "8k", "16k" }

    local M = { win = nil, dirty = true, lay = {}, focus = 1, drag = nil, presets = {} }
    local th = J.theme()
    local escale, elh = J.font()
    local EW, EH = 0, 0
    local view                      -- an audio.eq for drawing the curve

    --[[
      TODO (your piece): the slider. A slider is a tall rectangle r (r.x,
      r.y, r.w, r.h): +MAX dB at its top, 0 dB in the middle, -MAX dB at
      its bottom, in a straight line. The same three functions serve the
      10 bands and the preamp.

      M.slider_y(r, db) -> the y (a whole number) of the knob's centre.
      M.slider_db(r, y) -> the dB at y: the other way round, held to
                           -MAX..MAX (a drag goes past the ends), and
                           rounded to half a dB.
      draw_slider(w, r, db, active)
                        -- in window w: the track (a thin bar down the
                           middle of r), a mark across it at 0 dB, and the
                           knob at M.slider_y(r, db): wider than the track,
                           not taller than about elh / 2. While active (the
                           keys' slider, or the one dragged) the knob in
                           th.accent and its value written just above r
                           ("+3.5", "0", "-12": in escale, centred over r;
                           w:textwidth(text, escale) says how wide);
                           otherwise the knob in th.scroll_thumb.
                           Colours: th.scroll_track for the track,
                           th.text_dim for the 0 dB mark, th.text for the
                           value.

      Done when the jukebox self-test's slider checks pass (top +12,
      bottom -12, middle 0, held past the ends, a drag to the top gives
      +12 dB) and the window looks right: E, or the EQ button.
    ]]
    function M.slider_y(r, db)
        local half_height = r.h // 2
        if db >= MAX then
            return r.y
        end

        if db <= -MAX then
            return r.y + r.h
        end

        return math.floor(r.y + half_height - db * half_height / MAX + 0.5)
    end

    function M.slider_db(r, y)
        local half_height = r.h // 2
        local mid = r.y + half_height

        local v = (((mid - y) * MAX) / half_height)
        v = math.max(-MAX, math.min(MAX, v))
        return math.floor(v * 2 + 0.5) / 2
    end

    -- The track down the middle, the 0 dB mark across it, the knob; the
    -- value above while active. (Written by Claude, as asked.)
    local function draw_slider(w, r, db, active)
        local cx = r.x + r.w // 2
        local t = math.max(2, elh // 6)             -- the track's width
        w:fill(cx - t // 2, r.y, t, r.h, th.scroll_track)
        local zy = M.slider_y(r, 0)
        local mark = math.max(6, r.w // 3)
        w:fill(cx - mark // 2, zy, mark, 1, th.text_dim)
        local kw, kh = math.max(10, r.w * 2 // 3), math.max(6, elh // 2)
        local ky = M.slider_y(r, db)
        w:fill(cx - kw // 2, ky - kh // 2, kw, kh, active and th.accent or th.scroll_thumb)
        if th.line > 0 then
            frame({ x = cx - kw // 2, y = ky - kh // 2, w = kw, h = kh }, th.outline, 1, w)
        end
        if active then
            local v = db == 0 and "0" or (db == math.floor(db) and ("%+d"):format(db) or ("%+.1f"):format(db))
            w:text(cx - w:textwidth(v, escale) // 2, r.y - elh - 4, v, th.text, escale)
        end
    end

    -- ---- Presets ---------------------------------------------------------
    -- Built in: shown translated, kept by their English names (in the
    -- settings too). Own: as the user named them.
    local BUILTIN = {
        { name = "Flat",         gains = { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 } },
        { name = "Rock",         gains = { 5, 4, 3, 1, -1, -1, 1, 3, 4, 5 } },
        { name = "Pop",          gains = { -1, 1, 3, 4, 3, 1, -1, -1, 0, 1 } },
        { name = "Jazz",         gains = { 3, 2, 1, 2, -1, -1, 0, 1, 2, 3 } },
        { name = "Classical",    gains = { 3, 2, 1, 0, 0, 0, -1, -1, 0, 2 } },
        { name = "Bass boost",   gains = { 7, 6, 5, 3, 1, 0, 0, 0, 0, 0 } },
        { name = "Treble boost", gains = { 0, 0, 0, 0, 0, 1, 3, 5, 6, 7 } },
        { name = "Vocal",        gains = { -2, -2, -1, 1, 3, 4, 4, 2, 0, -1 } },
    }
    local _names = { _("Flat"), _("Rock"), _("Pop"), _("Jazz"), _("Classical"),   -- (for xgettext)
                     _("Bass boost"), _("Treble boost"), _("Vocal") }
    M.file = J.config_dir .. "/eq.presets"       -- the user's presets (the self-test moves it)

    --[[
      The presets file.

      M.read_presets(path) -> a list of { name =, gains = { 10 numbers },
                              pre =, auto = }, in the file's order. One
                              preset a line: the 10 gains, the preamp and
                              Auto (1 or 0), separated by spaces, then the
                              name: the rest of the line (it may have
                              spaces in it; no spaces around it).
                                5 4 3 1 -1 -1 1 3 4 5 0 1 My rock
                              Skipped: empty lines, lines starting with #,
                              and lines that do not fit (fewer than 12
                              numbers, a gain or the preamp outside
                              -12..12, Auto not 0 or 1, no name). No file:
                              an empty list.
      M.write_presets(path, list) -> true, or nil and a message (as
                              io.open gives it): every preset of list, one
                              a line as above, numbers with "%g" (2, -1.5).

      Done when the self-test's preset file checks pass: a list written
      and read back is the same, and the bad lines of a hand-made file are
      skipped.
    ]]
    -- (Written by Claude, as asked.)
    local function parse(line)
        line = line:match("^%s*(.-)%s*$")
        if line == "" or line:sub(1, 1) == "#" then return nil end
        local n, pos = {}, 1
        for _k = 1, BANDS + 2 do
            local word, after = line:match("^(%S+)%s*()", pos)
            local v = word and tonumber(word)
            if not v then return nil end
            n[#n + 1], pos = v, after
        end
        local name = line:sub(pos)
        for i = 1, BANDS + 1 do
            if n[i] < -MAX or n[i] > MAX then return nil end
        end
        local auto = n[BANDS + 2]
        if (auto ~= 0 and auto ~= 1) or name == "" then return nil end
        local gains = {}
        for i = 1, BANDS do gains[i] = n[i] end
        return { name = name, gains = gains, pre = n[BANDS + 1], auto = auto == 1 }
    end

    function M.read_presets(path)
        local list = {}
        local f = io.open(path, "r")
        if not f then return list end
        for line in f:lines() do
            local p = parse(line)
            if p then list[#list + 1] = p end
        end
        f:close()
        return list
    end

    function M.write_presets(path, list)
        local f, err = io.open(path, "w")
        if not f then return nil, err end
        for _k, p in ipairs(list) do
            local t = {}
            for i = 1, BANDS do t[i] = ("%g"):format(p.gains[i] or 0) end
            t[#t + 1] = ("%g"):format(p.pre or 0)
            t[#t + 1] = p.auto and "1" or "0"
            t[#t + 1] = p.name
            f:write(table.concat(t, " "), "\n")
        end
        local ok, werr = f:close()
        if not ok then return nil, werr end
        return true
    end

    local function copy(g)
        local t = {}
        for i = 1, BANDS do t[i] = g[i] or 0 end
        return t
    end

    -- The list: the built-in ones, then the user's own (marked own).
    function M.load_presets()
        M.presets = {}
        for _k, p in ipairs(BUILTIN) do
            M.presets[#M.presets + 1] = { name = p.name, gains = p.gains, pre = 0, auto = true }
        end
        for _k, p in ipairs(M.read_presets(M.file)) do
            p.own = true
            M.presets[#M.presets + 1] = p
        end
    end

    local function builtin(name)
        for _k, p in ipairs(BUILTIN) do
            if p.name:lower() == name:lower() or _(p.name):lower() == name:lower() then return p end
        end
    end

    local function find(name)
        for k, p in ipairs(M.presets) do if p.name == name then return k, p end end
    end

    -- The name to show: a built-in one translated, "Custom" once changed.
    function M.preset_label()
        local _k, p = find(eqs.preset or "")
        if not p then return _("Custom") end
        return p.own and p.name or _(p.name)
    end

    function M.apply_preset(k)
        local p = M.presets[k]
        if not p then return end
        eqs.gains = copy(p.gains)
        eqs.pre, eqs.auto, eqs.preset, eqs.on = p.pre or 0, p.auto ~= false, p.name, true
        J.apply()
        M.dirty = true
    end

    -- The next (d = 1) or previous (-1) preset, round.
    function M.step_preset(d)
        local n = #M.presets
        if n == 0 then return end
        local k = find(eqs.preset or "")
        k = k and ((k - 1 + d) % n + 1) or (d > 0 and 1 or n)
        M.apply_preset(k)
    end

    local function own_list()
        local t = {}
        for _k, p in ipairs(M.presets) do if p.own then t[#t + 1] = p end end
        return t
    end

    -- The settings as the user's preset `name` (replacing one of that
    -- name). true, or nil and why not.
    function M.save_preset(name)
        name = (name or ""):match("^%s*(.-)%s*$")
        if name == "" then return nil, _("The preset needs a name.") end
        if builtin(name) then return nil, _("A built-in preset has that name.") end
        local list = own_list()
        local entry = { name = name, gains = copy(eqs.gains), pre = eqs.pre, auto = eqs.auto }
        local k
        for i, p in ipairs(list) do if p.name == name then k = i end end
        list[k or #list + 1] = entry
        if M.file:sub(1, #J.config_dir) == J.config_dir then J.make_config_dir() end
        local ok, err = M.write_presets(M.file, list)
        if not ok then return nil, err end
        M.load_presets()
        eqs.preset = name
        M.dirty = true
        return true
    end

    -- The user's preset `name` goes. true, or nil and why not.
    function M.delete_preset(name)
        local _k, p = find(name or "")
        if not p then return nil, _("There is no such preset.") end
        if not p.own then return nil, _("Built-in presets cannot be deleted.") end
        local list = {}
        for _i, q in ipairs(own_list()) do if q.name ~= name then list[#list + 1] = q end end
        local ok, err = M.write_presets(M.file, list)
        if not ok then return nil, err end
        M.load_presets()
        if eqs.preset == name then eqs.preset = "" end
        M.dirty = true
        return true
    end

    -- The buttons with dialogs (modal: the sound waits while one is open).
    local function ask_save()
        local _k, p = find(eqs.preset or "")
        local name = gfx.input(_("The preset's name:"), p and p.own and p.name or "")
        if not name then return end
        local ok, err = M.save_preset(name)
        if not ok then gfx.error(err) end
    end

    local function ask_delete()
        local _k, p = find(eqs.preset or "")
        if not p then return end
        if not p.own then gfx.info(_("Built-in presets cannot be deleted.")) return end
        if gfx.confirm(_("Delete the preset \"%s\"?"):format(p.name)) then
            local ok, err = M.delete_preset(p.name)
            if not ok then gfx.error(err) end
        end
    end

    -- Rows and columns from the line height.
    local function layout()
        local L = M.lay
        local bh = elh + 12
        local col = math.max(elh * 2, 28)           -- a slider's column
        local tw = 3 * elh                          -- the scale's "+12"
        local x0 = PAD + tw + 4
        local y0 = PAD + bh + 8 + elh + 4           -- room for a value above
        local sh = elh * 8
        L.scale = { x = PAD, y = y0, w = tw, h = sh }
        L.slider = { [0] = { x = x0, y = y0, w = col, h = sh } }
        local bx = x0 + col + elh
        for i = 1, BANDS do
            L.slider[i] = { x = bx + (i - 1) * col, y = y0, w = col, h = sh }
        end
        L.bands = { x = bx, y = y0, w = BANDS * col, h = sh }
        L.names_y = y0 + sh + 4
        EW = bx + BANDS * col + PAD
        local py = L.names_y + elh + 10             -- the presets' row
        EH = py + bh + PAD
        local function width(label)
            local tw2 = M.win and M.win:textwidth(label, escale) or #label * elh // 2
            return math.max(bh * 2, tw2 + 16)
        end
        L.prev = { x = PAD, y = py, w = bh, h = bh, label = "<" }
        L.preset = { x = PAD + bh + 4, y = py, w = elh * 9, h = bh }
        L.next = { x = L.preset.x + L.preset.w + 4, y = py, w = bh, h = bh, label = ">" }
        local del, sav = _("Delete"), _("Save as")
        L.delete = { x = EW - PAD - width(del), y = py, w = width(del), h = bh, label = del }
        L.save = { x = L.delete.x - 6 - width(sav), y = py, w = width(sav), h = bh, label = sav }
        local x = PAD
        for _k, n in ipairs({ "on", "auto" }) do
            local label = n == "on" and _("On") or _("Auto")
            L[n] = { x = x, y = PAD, w = width(label), h = bh, label = label }
            x = x + L[n].w + 6
        end
        local label = _("Reset")
        L.reset = { x = EW - PAD - width(label), y = PAD, w = width(label), h = bh, label = label }
    end

    local function button(n, active)
        local w, r = M.win, M.lay[n]
        local bg = active and th.default_button or th.button
        local fg = active and th.default_button_text or th.button_text
        w:fill(r.x, r.y, r.w, r.h, bg)
        if th.line > 0 then frame(r, th.outline, math.min(th.line, 2), w) end
        local label = th.uppercase and r.label:upper() or r.label
        w:text(r.x + (r.w - w:textwidth(label, escale)) // 2, r.y + (r.h - elh) // 2, label, fg, escale)
    end

    -- The response, as a line over the band sliders: at each pair of
    -- pixel columns the frequency between the bands' (a slider an
    -- octave), its dB on the sliders' scale. Only while the EQ is on.
    local function curve()
        if not eqs.on then return end
        view = view or audio.eq(44100, 2)
        view:set(eqs.gains, J.preamp())
        local L = M.lay
        local b = L.bands
        local col = b.w / BANDS
        local freqs = {}
        for x = 0, b.w - 1, 2 do
            freqs[#freqs + 1] = 31.25 * 2 ^ ((x - col / 2) / col)   -- the first slider's centre: 31 Hz
        end
        local r, last = L.slider[1], nil
        for k, v in ipairs(view:response(freqs)) do
            local y = M.slider_y(r, math.max(-MAX, math.min(MAX, v)))
            local y1, y2 = last or y, y
            if y1 > y2 then y1, y2 = y2, y1 end
            M.win:fill(b.x + (k - 1) * 2, y1 - 1, 2, y2 - y1 + 2, th.accent)
            last = y
        end
    end

    function M.draw()
        local w, L = M.win, M.lay
        w:fill(0, 0, EW, EH, th.window)
        button("on", eqs.on)
        button("auto", eqs.auto)
        button("reset", false)
        local sc, r = L.scale, L.slider[1]
        for _k, v in ipairs({ MAX, 0, -MAX }) do
            local t = v > 0 and ("+%d"):format(v) or tostring(v)
            w:text(sc.x + sc.w - w:textwidth(t, escale), M.slider_y(r, v) - elh // 2, t, th.text_dim, escale)
        end
        for i = 0, BANDS do
            local s = L.slider[i]
            draw_slider(w, s, i == 0 and J.preamp() or eqs.gains[i], i == M.focus or i == M.drag)
            local name = i == 0 and _("Pre") or NAMES[i]
            w:text(s.x + (s.w - w:textwidth(name, escale)) // 2, L.names_y, name,
                   i == 0 and th.text_dim or th.text, escale)
        end
        curve()
        button("prev", false)
        button("next", false)
        local pr = L.preset
        w:fill(pr.x, pr.y, pr.w, pr.h, th.field)
        if th.line > 0 then frame(pr, th.outline, 1, w) end
        local label = M.preset_label()
        while #label > 1 and w:textwidth(label, escale) > pr.w - 12 do   -- text is not clipped
            label = label:sub(1, utf8.offset(label, -1) - 1)
        end
        w:text(pr.x + 6, pr.y + (pr.h - elh) // 2, label, eqs.preset == "" and th.text_dim or th.text, escale)
        button("save", false)
        button("delete", false)
        w:show()
        M.dirty = false
    end

    -- Slider i to db: the preamp (Auto goes off) or a band. Moving one
    -- switches the EQ on: it is there to be heard.
    function M.set(i, db)
        db = math.max(-MAX, math.min(MAX, db))
        if i == 0 then eqs.pre, eqs.auto = db, false else eqs.gains[i] = db end
        eqs.on, eqs.preset = true, ""                -- changed: no preset now
        J.apply()
        M.dirty = true
    end

    function M.reset()
        for i = 1, BANDS do eqs.gains[i] = 0 end
        eqs.pre, eqs.preset = 0, "Flat"
        J.apply()
        M.dirty = true
    end

    local function toggle(k)
        eqs[k] = not eqs[k]
        J.apply()
        M.dirty = true
    end

    local function slider_at(x, y)
        for i = 0, BANDS do
            local s = M.lay.slider[i]
            if x >= s.x and x < s.x + s.w and y >= s.y - elh // 2 and y < s.y + s.h + elh // 2 then
                return i
            end
        end
    end

    function M.event(e)
        local L = M.lay
        if e.type == "mouse" then
            if e.kind == "press" and e.left then
                if inside(L.on, e.x, e.y) then toggle("on")
                elseif inside(L.auto, e.x, e.y) then toggle("auto")
                elseif inside(L.reset, e.x, e.y) then M.reset()
                elseif inside(L.prev, e.x, e.y) then M.step_preset(-1)
                elseif inside(L.next, e.x, e.y) then M.step_preset(1)
                elseif inside(L.save, e.x, e.y) then ask_save()
                elseif inside(L.delete, e.x, e.y) then ask_delete()
                else
                    local i = slider_at(e.x, e.y)
                    if i then
                        M.drag, M.focus = i, i
                        M.set(i, M.slider_db(L.slider[i], e.y))
                    end
                end
            elseif e.kind == "move" and M.drag then
                M.set(M.drag, M.slider_db(L.slider[M.drag], e.y))
            elseif e.kind == "release" and M.drag then
                M.drag, M.dirty = nil, true
            elseif e.kind == "wheel" then           -- the wheel towards you: down
                local i = slider_at(e.x, e.y)
                if i then
                    M.focus = i
                    M.set(i, (i == 0 and J.preamp() or eqs.gains[i]) - e.wheel)
                end
            end
        elseif e.type == "key" and e.pressed then
            local sc = e.scancode
            local c = e.char and e.char:lower()
            local now = M.focus == 0 and J.preamp() or eqs.gains[M.focus]
            if e.extended and sc == 0x4b then M.focus, M.dirty = math.max(0, M.focus - 1), true       -- Left
            elseif e.extended and sc == 0x4d then M.focus, M.dirty = math.min(BANDS, M.focus + 1), true
            elseif sc == 0x0f then M.focus, M.dirty = (M.focus + 1) % (BANDS + 1), true               -- Tab
            elseif e.extended and sc == 0x48 then M.set(M.focus, now + 1)                             -- Up
            elseif e.extended and sc == 0x50 then M.set(M.focus, now - 1)                             -- Down
            elseif e.extended and sc == 0x47 then M.set(M.focus, 0)                                   -- Home
            elseif e.extended and sc == 0x49 then M.step_preset(-1)                                   -- PgUp
            elseif e.extended and sc == 0x51 then M.step_preset(1)                                    -- PgDn
            elseif c == "o" then toggle("on")
            elseif c == "a" then toggle("auto")
            else
                J.key(e)
            end
        end
    end

    function M.show()
        if M.win then return end
        th = J.theme()
        escale, elh = J.font()                      -- the player's font: the size first
        layout()
        local px, py = J.place()
        M.win = gfx.open(EW, EH, _("Equalizer"), { x = math.max(0, (px or 0) - EW - 16), y = py })
        if not M.win then return end
        escale, elh = M.win:uifont()
        layout()
        eqs.shown, M.dirty = true, true
    end

    function M.hide()
        if M.win then M.win:close() end
        M.win, M.drag, eqs.shown = nil, nil, false
    end

    function M.toggle()
        if M.win then M.hide() else M.show() end
    end

    M.load_presets()
    return M
end
