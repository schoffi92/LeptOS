-- luadlg: dialogs and the clipboard in the LeptOS simulator (make sim-check).
--
-- Each dialog is LeptOS's own program (msgbox, inputbox, filedlg, formdlg),
-- started from /bin by libgfx as on LeptOS; driver.txt answers them with
-- keys. The clipboard: the PC's (LEPTOS_SIM_CLIPBOARD) arrives through
-- simscreen and clipd. PASS/FAIL lines; the exit code is the failures.
local gfx = require "gfx"
local sys = require "sys"

local failures = 0
local function check(ok, what)
    print((ok and "PASS" or "FAIL") .. " luadlg: " .. what)
    io.stdout:flush()
    if not ok then failures = failures + 1 end
end

local function eventually(f)            -- true within 3 s
    local t = gfx.clock()
    repeat
        if f() then return true end
        local t2 = gfx.clock()
        repeat until gfx.clock() - t2 >= 50   -- no window of our own to wait on
    until gfx.clock() - t > 3000
    return false
end

check(eventually(function() return sys.clipboard() == "from the PC" end),
      "the PC's clipboard reaches LeptOS: " .. tostring(sys.clipboard()))
check(sys.setclipboard("from LeptOS") and sys.clipboard() == "from LeptOS", "sys.setclipboard")

check(gfx.message("First: press Enter", "info", "okcancel") == true, "a message box, Enter: OK")
check(gfx.input("Your name?") == "jack", "an input box: typed jack")
check(gfx.savefile(nil, "/home/jack") == "/home/jack/out.txt", "the save dialog: out.txt")
check(gfx.pickcolor(0x336699) == 0x336699, "the colour dialog (a form): Enter keeps it")
check(gfx.message("Second: press Esc", "warning", "yesno") == false, "a message box, Esc: No")

print("luadlg: " .. failures .. " failure(s)")
os.exit(failures)
