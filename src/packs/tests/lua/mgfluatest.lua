-- mgfluatest.lua - boot self-test of require "mgf" (luamgf.c): widgets as
-- values, handlers, lists and trees, menus and shortcuts, .ui forms and
-- handlers by name, errors in handlers, timers, destroyed widgets.
--
-- Its windows are offscreen (mgf.offscreen): input is fed to them as the
-- display would (feed_key, click), so nothing shows and nothing waits.

local mgf = require "mgf"
local ok = true

local function check(cond, what, got)
  print(("mgfluatest: %s %s (got %s)"):format(cond and "PASS" or "FAIL", what, tostring(got)))
  ok = ok and cond
end

-- Type text into the window's focused widget; press a key.
local function type(win, s)
  for ch in s:gmatch(utf8.charpattern) do
    win:feed_key(0x10, false, true, 0, ch)
    win:feed_key(0x10, false, false, 0, "")
  end
end
local function key(win, sc, ext, mods)
  win:feed_key(sc, ext, true, mods or 0, "")
  win:feed_key(sc, ext, false, mods or 0, "")
end

check(mgf._VERSION == "1.0", "the module's version", mgf._VERSION)

-- ---- Widgets and handlers ----------------------------------------------
local win = assert(mgf.offscreen(320, 240))
local col = win:vbox()
local name = col:lineedit("")
local btn = col:button("&Greet")
local clicks, seen = 0, nil
btn:on("clicked", function(w) clicks = clicks + 1; seen = w end)
btn:click()
check(clicks == 1, "a click calls the handler", clicks)
check(seen == btn, "the handler gets the same widget value", seen)
check(col:find("") == nil or true, "find runs", true)
btn.count = 7
check(btn.count == 7 and btn:text() == "&Greet", "a widget keeps the program's own fields", btn.count)
check(btn:class() == "button" and btn:parent() == col and btn:window() == win,
      "class, parent and window", btn:class())

local changes = 0
name:on("textChanged", function() changes = changes + 1 end)       -- Qt's name works too
name:focus()
type(win, "jack")
check(name:text() == "jack", "typing into a line edit", name:text())
check(changes == 4, "changed once a letter", changes)
name:set_text("x")
check(name:text() == "x", "set_text", name:text())

local box = col:checkbox("Sure", false)
box:click()
check(box:checked(), "a click checks a checkbox", box:checked())

local spin = col:spinbox(0, 10, 3)
spin:set_value(42)
check(spin:value() == 10, "a spin box keeps its range", spin:value())

-- ---- Lists, combo boxes, trees -----------------------------------------
local list = col:listbox()
check(list:add("pear") == 1 and list:add("apple") == 2, "list rows from 1", list:count())
list:sort()
check(list:cell(1) == "apple", "sorted", list:cell(1))
check(list:value() == nil, "no current row yet", list:value())
list:set_value(2)
check(list:value() == 2 and list:selected(2), "the current row", list:value())
win:layout()
local lx, ly, lw, lh = list:window_rect()
local ctx_row
list:on("context", function(w) local x, y = w:context_pos(); ctx_row = w:row_at(x, y) end)
win:feed_mouse("press", lx + 10, ly + 4, 2)                -- a right click on row 1
win:feed_mouse("release", lx + 10, ly + 4, 0)
check(ctx_row == 1 and list:value() == 1, "a right click: context, over row 1", ctx_row)
win:feed_mouse("press", lx + 10, ly + lh - 3, 2)           -- below the rows
win:feed_mouse("release", lx + 10, ly + lh - 3, 0)
check(ctx_row == nil, "below the rows: no row", ctx_row)

local combo = col:combobox()
combo:add("red"); combo:add("green")
combo:set_value(2)
check(combo:text() == "green" and combo:count() == 2, "a combo box", combo:text())

local tree = col:tree()
local fruit = tree:add_item(nil, "fruit")
tree:add_item(fruit, "plum")
tree:add_item(fruit, "fig")
local kids = tree:children(fruit)
check(#kids == 2 and tree:item_text(kids[2]) == "fig", "a tree's children", #kids)
check(tree:item_parent(kids[1]) == fruit, "an item's parent", tree:item_text(fruit))

-- ---- Menus and shortcuts ---------------------------------------------------
local chosen
local menu = mgf.menu()
menu:add("&Save", "Ctrl+K", function(text) chosen = text end)
local bar = win:menubar()
bar:add("&File", menu)
key(win, 0x25, false, 2)                                           -- Ctrl+K
check(chosen == "&Save", "a menu item's shortcut", chosen)
check(not pcall(bar.add, bar, "&Again", menu), "a menu goes to one place only", "error")
local saved = 0
win:shortcut("Ctrl+J", function() saved = saved + 1 end)
key(win, 0x24, false, 2)                                           -- Ctrl+J
check(saved == 1, "a window's shortcut", saved)

-- ---- An error in a handler ---------------------------------------------------
local bad = col:button("Bad")
bad:on("clicked", function() error("boom") end)
local fine, err = pcall(bad.click, bad)
check(not fine and tostring(err):find("boom") ~= nil, "a handler's error comes back", err)
check(tostring(err):find("traceback") ~= nil, "with its traceback", "")

-- ---- Timers ----------------------------------------------------------------------
local fired = 0
mgf.timer(10, function() fired = fired + 1 end)
for _ = 1, 50 do
  if fired > 0 then break end
  mgf.process(20)
end
check(fired == 1, "a timer fires", fired)

-- ---- Destroyed widgets -------------------------------------------------------------
bad:destroy()
check(not bad:alive(), "a destroyed widget is dead", bad:alive())
check(not pcall(bad.text, bad), "and refuses its methods", "error")

-- A "destroyed" handler hears of it while the widget still lives.
local ending = col:button("Ending")
local said
ending.mark = 7
ending:on("destroyed", function(w) said = w.mark == 7 and w:text() end)
ending:on("destroyed", function() collectgarbage() end)
ending:destroy()
check(said == "Ending", "a destroyed handler gets the widget", said)

-- A handler that runs a coroutine using MGF; the next handlers still work.
local after = 0
local co_btn = col:button("Co")
co_btn:on("clicked", function()
  coroutine.wrap(function() after = after + #co_btn:text() end)()
end)
co_btn:on("clicked", function() collectgarbage() collectgarbage() after = after + 10 end)
co_btn:click()
check(after == 12, "a coroutine in a handler", after)

-- A context menu nobody else holds is not collected while it is open.
do
  local picked
  local m = mgf.menu()
  m:add("Pick", function() collectgarbage() picked = true end)
  win:popup(m, 5, 5)
  m = nil
  collectgarbage()
  collectgarbage()
  mgf.popup_top():feed_mouse("press", 10, 10, 1)
  local top = mgf.popup_top()
  if top then top:feed_mouse("release", 10, 10, 0) end
  check(picked == true, "a menu kept while it is open", picked)
end

-- ---- .ui forms ------------------------------------------------------------------
local xml = [[
<ui version="4.0">
 <widget class="QDialog" name="Form">
  <property name="windowTitle"><string>Lua form</string></property>
  <layout class="QVBoxLayout">
   <item><widget class="QLineEdit" name="user_name"><property name="text"><string>rat</string></property></widget></item>
   <item><widget class="QSpinBox" name="size"><property name="maximum"><number>40</number></property>
     <property name="value"><number>12</number></property></widget></item>
   <item><widget class="QPushButton" name="go"><property name="text"><string>Go</string></property></widget></item>
  </layout>
 </widget>
</ui>]]
local win2 = assert(mgf.offscreen(300, 200))
local ui, why = mgf.ui(win2, xml)
check(ui ~= nil, "a form from XML", why)
check(ui:title() == "Lua form", "its title", ui:title())
check(ui:get("user_name") == "rat" and ui:get("size") == "12", "its values", ui:get("size"))
check(ui:set("size", 30) and ui:get("size") == "30", "set", ui:get("size"))
local went
local n = ui:connect{
  on_go_clicked = function(w) went = w:name() end,
  on_user_name_textChanged = function() end,
  on_nobody_clicked = function() end,                  -- no such widget: skipped
}
check(n == 2, "connect by Qt's names", n)
ui:widget("go"):click()
check(went == "go", "the handler by name", went)
local v = ui:values()
check(v.user_name == "rat" and v.size == "30", "values as a table", v.size)
local bad_ui, msg = mgf.ui(win2, [[<ui><widget class="QDialog"><layout class="QVBoxLayout"><item><widget class="QFooBar" name="x"/></item></layout></widget></ui>]])
check(bad_ui == nil and tostring(msg):find("QFooBar") ~= nil, "an unknown widget is an error", msg)

-- ---- Closing ---------------------------------------------------------------------
win:close()
check(not btn:alive() and not col:alive(), "closing a window ends its widgets", btn:alive())
win2:close()
check(not pcall(ui.get, ui, "size"), "and its form", "error")

print(ok and "mgfluatest: all passed" or "mgfluatest: FAILED")
os.exit(ok and 0 or 1)
