-- view_test: src/view.lua, the Image Viewer's zoom and pan (lua --test /apps/imageview)
local test = require "test"
local view = require "view"

local W, H = 800, 600
local function new(iw, ih)
    local v = view.new(function() return W, H end)
    v:set_image(iw, ih)
    v:fit()
    return v
end

test.case("a big picture is fitted, never enlarged", function()
    test.eq(new(1600, 1200):cur_scale(), 0.5)
    test.eq(new(100, 50):cur_scale(), 1)
end)

test.case("fitted, it is centred and fills the view", function()
    local x, y, w, h = new(1600, 1200):placement()
    test.eq({ x, y, w, h }, { 0, 0, 800, 600 })
end)

test.case("no picture: scale 1, nothing to clamp", function()
    local v = view.new(function() return W, H end)
    test.eq(v:fit_scale(), 1)
    v:clamp()
    test.eq({ v.cx, v.cy }, { 0, 0 })
end)

test.case("zoom keeps the point under the pointer, then clamps", function()
    local v = new(1600, 1200)
    v:set_zoom(2, 0, 0)
    test.eq(v.zoom, 2)
    test.eq({ v.cx, v.cy }, { 200, 150 })    -- the top-left corner, no empty band
    test.ok(v:beyond(), "bigger than the view")
end)

test.case("zoom stays between ZOOM_MIN and ZOOM_MAX", function()
    local v = new(1600, 1200)
    v:set_zoom(1000)
    test.eq(v.zoom, view.ZOOM_MAX)
    v:set_zoom(0)
    test.eq(v.zoom, view.ZOOM_MIN)
end)

test.case("panning stops at the edges", function()
    local v = new(1600, 1200)
    v:set_zoom(1)
    v:pan(-10000, -10000)
    test.eq({ v.cx, v.cy }, { 400, 300 })
    v:pan(10000, 10000)
    test.eq({ v.cx, v.cy }, { 1200, 900 })
end)

test.case("a smaller picture stays centred when panned", function()
    local v = new(100, 50)
    v:pan(30, 30)
    test.eq({ v.cx, v.cy }, { 50, 25 })
    test.ok(not v:beyond())
end)

test.case("the window growing keeps the fit", function()
    local v = new(1600, 1200)
    W, H = 1600, 1200
    test.near(v:cur_scale(), 1)
    W, H = 800, 600
end)
