-- calc.lua - a small graphical calculator for LeptOS, written in Lua.
-- Uses the `gfx` module (require "gfx") for its window, drawing and events.
--
-- Works with the mouse (click the buttons) or the keyboard:
--   0-9 . enter digits,  + - * /  operators,  Enter or =  equals,
--   c clears,  Backspace deletes,  Esc or q quits.

local gfx = require "gfx"
local sys = require "sys"
local _ = sys.gettext("calc")     -- its words in the user's language (sys 1.2)

local W, H = 240, 320
local M = 10                      -- outer margin
local DISP_H = 54                 -- display height
local GY = M + DISP_H + 10        -- grid top
local COLS, ROWS = 4, 5
local CELL_W = (W - 2 * M) // COLS
local CELL_H = (H - GY - M) // ROWS

-- colours (0xRRGGBB)
local C_BG      = 0x0e141b
local C_DISP_BG = 0x1b2530
local C_DISP_TX = 0xffffff
local C_DIGIT   = 0x2b333d
local C_OP      = 0x3b4b5e
local C_WARM    = 0x7a3b3b       -- clear / backspace
local C_EQ      = 0x2e7d46       -- equals
local C_LABEL   = 0xffffff

-- the button grid: {label, kind}. kind drives the action; "" is a gap.
local buttons = {
    {"C","clear"}, {"<","back"},  {"/","op"}, {"*","op"},
    {"7","dig"},   {"8","dig"},   {"9","dig"},{"-","op"},
    {"4","dig"},   {"5","dig"},   {"6","dig"},{"+","op"},
    {"1","dig"},   {"2","dig"},   {"3","dig"},{"=","eq"},
    {"0","dig"},   {".","dot"},   {"",""},    {"",""},
}

-- calculator state
local entry = "0"     -- what the display shows / the number being typed
local acc   = nil     -- the running value
local op    = nil     -- a pending operator, or nil
local fresh = true    -- next digit starts a new entry

local function fmt(n)
    if n ~= n or n == math.huge or n == -math.huge then return "err" end
    if n == math.floor(n) and math.abs(n) < 1e15 then
        return string.format("%d", n)
    end
    return string.format("%.10g", n)
end

local function apply(a, o, b)
    if o == "+" then return a + b end
    if o == "-" then return a - b end
    if o == "*" then return a * b end
    if o == "/" then
        if b == 0 then return nil end
        return a / b
    end
    return b
end

local function reset()
    entry, acc, op, fresh = "0", nil, nil, true
end

local function on_digit(d)
    if entry == "err" then reset() end
    if fresh then
        entry, fresh = d, false
    elseif entry == "0" then
        entry = d
    else
        entry = entry .. d
    end
end

local function on_dot()
    if entry == "err" then reset() end
    if fresh then
        entry, fresh = "0.", false
    elseif not entry:find("%.", 1, true) then
        entry = entry .. "."
    end
end

local function on_op(o)
    if entry == "err" then return end
    local x = tonumber(entry)
    if acc == nil then
        acc = x
    elseif op then
        acc = apply(acc, op, x)
        if acc == nil then entry, acc, op, fresh = "err", nil, nil, true; return end
    end
    op, fresh = o, true
    entry = fmt(acc)
end

local function on_eq()
    if entry == "err" then return end
    if op and acc ~= nil then
        local x = tonumber(entry)
        local r = apply(acc, op, x)
        entry = r == nil and "err" or fmt(r)
    end
    acc, op, fresh = nil, nil, true
end

local function on_back()
    if entry == "err" then reset(); return end
    if not fresh then
        entry = entry:sub(1, -2)
        if entry == "" then entry, fresh = "0", true end
    end
end

local function act(label, kind)
    if kind == "dig" then on_digit(label)
    elseif kind == "dot" then on_dot()
    elseif kind == "op" then on_op(label)
    elseif kind == "eq" then on_eq()
    elseif kind == "clear" then reset()
    elseif kind == "back" then on_back()
    end
end

-- drawing ------------------------------------------------------------------

local function cell_rect(i)
    local col = (i - 1) % COLS
    local row = (i - 1) // COLS
    return M + col * CELL_W, GY + row * CELL_H, CELL_W, CELL_H
end

local function btn_color(kind)
    if kind == "dig" or kind == "dot" then return C_DIGIT end
    if kind == "op" then return C_OP end
    if kind == "eq" then return C_EQ end
    if kind == "clear" or kind == "back" then return C_WARM end
    return C_BG
end

local function draw(w)
    w:fill(0, 0, W, H, C_BG)
    -- display, right-aligned
    w:fill(M, M, W - 2 * M, DISP_H, C_DISP_BG)
    local tw = w:textwidth(entry, 3)
    local tx = W - M - 8 - tw
    if tx < M + 6 then tx = M + 6 end
    w:text(tx, M + (DISP_H - 24) // 2, entry, C_DISP_TX, 3)
    -- buttons
    for i = 1, #buttons do
        local label, kind = buttons[i][1], buttons[i][2]
        if kind ~= "" then
            local x, y, cw, ch = cell_rect(i)
            w:fill(x + 2, y + 2, cw - 4, ch - 4, btn_color(kind))
            local lw = w:textwidth(label, 3)
            w:text(x + (cw - lw) // 2, y + (ch - 24) // 2, label, C_LABEL, 3)
        end
    end
    w:show()
end

local function hit(mx, my)
    if my < GY then return nil end
    local col = (mx - M) // CELL_W
    local row = (my - GY) // CELL_H
    if col < 0 or col >= COLS or row < 0 or row >= ROWS then return nil end
    local i = row * COLS + col + 1
    local b = buttons[i]
    if b and b[2] ~= "" then return b[1], b[2] end
    return nil
end

-- main ---------------------------------------------------------------------

local w = assert(gfx.open(W, H, _("Calculator")))
w:focus()
draw(w)

while true do
    local e = w:wait()
    if e.type == "close" then
        break
    elseif e.type == "mouse" and e.kind == "press" and e.left then
        local label, kind = hit(e.x, e.y)
        if label then act(label, kind); draw(w) end
    elseif e.type == "key" and e.pressed then
        local c = e.char
        if e.scancode == 0x01 then                 -- Esc
            break
        elseif e.scancode == 0x0e then             -- Backspace
            on_back(); draw(w)
        elseif e.scancode == 0x1c then             -- Enter
            on_eq(); draw(w)
        elseif c == "q" then
            break
        elseif c and c:find("[0-9]") then
            on_digit(c); draw(w)
        elseif c == "." then
            on_dot(); draw(w)
        elseif c == "+" or c == "-" or c == "*" or c == "/" then
            on_op(c); draw(w)
        elseif c == "=" then
            on_eq(); draw(w)
        elseif c == "c" or c == "C" then
            reset(); draw(w)
        end
    end
end

w:close()
