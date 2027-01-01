-- view.lua - the Image Viewer's zoom and pan: at what scale the picture
-- is shown, and which of its points is in the middle of the view.
--
-- Plain numbers, no drawing and no gfx, so tests can check it on their
-- own. A picture of iw x ih pixels is shown in a view of vw x vh (size()
-- says, as the window changes); zoom is nil for "fit" (never enlarged),
-- else the scale (1 = actual size); (cx, cy) is the picture's point at the
-- middle of the view.
--
--   local view = require "view"
--   local v = view.new(function() return 800, 600 end)
--   v:set_image(1600, 1200)
--   v:cur_scale()            --> 0.5 (fitted)
--   v:set_zoom(2, 10, 10)    -- 200%, the point under (10, 10) staying there

local view = {}
view.__index = view

view.ZOOM_MIN, view.ZOOM_MAX = 0.02, 32

-- size(): the view's width and height.
function view.new(size)
    return setmetatable({ size = size, iw = 0, ih = 0, zoom = nil, cx = 0, cy = 0 }, view)
end

-- The picture's size (0, 0 or nil: none).
function view:set_image(w, h)
    self.iw, self.ih = w or 0, h or 0
end

-- The scale that fits the picture in the view, at most 1.
function view:fit_scale()
    local vw, vh = self.size()
    if self.iw == 0 or self.ih == 0 then return 1 end
    return math.min(vw / self.iw, vh / self.ih, 1)
end

function view:cur_scale() return self.zoom or self:fit_scale() end

-- Keep the picture where it can be: centred along an axis where it is
-- smaller than the view, else with no empty band at an edge.
function view:clamp()
    if self.iw == 0 or self.ih == 0 then return end
    local s = self:cur_scale()
    local vw, vh = self.size()
    local function axis(c, size, len)
        if size * s <= len then return size / 2 end
        local half = len / 2 / s
        return math.max(half, math.min(size - half, c))
    end
    self.cx, self.cy = axis(self.cx, self.iw, vw), axis(self.cy, self.ih, vh)
end

-- Zoom to scale s (kept between ZOOM_MIN and ZOOM_MAX); the picture's point
-- under the view's (px, py) stays under it (the middle if not given).
function view:set_zoom(s, px, py)
    local vw, vh = self.size()
    px, py = px or vw / 2, py or vh / 2
    local old = self:cur_scale()
    s = math.max(view.ZOOM_MIN, math.min(view.ZOOM_MAX, s))
    local ix, iy = self.cx + (px - vw / 2) / old, self.cy + (py - vh / 2) / old
    self.zoom = s
    self.cx, self.cy = ix - (px - vw / 2) / s, iy - (py - vh / 2) / s
    self:clamp()
end

-- Back to fitted, centred.
function view:fit()
    self.zoom = nil
    self.cx, self.cy = self.iw / 2, self.ih / 2
end

-- Move by (dx, dy) view pixels.
function view:pan(dx, dy)
    local s = self:cur_scale()
    self.cx, self.cy = self.cx + dx / s, self.cy + dy / s
    self:clamp()
end

-- Is the picture bigger than the view (so the arrows move it)?
function view:beyond()
    local vw, vh = self.size()
    local s = self:cur_scale()
    return self.iw * s > vw + 1 or self.ih * s > vh + 1
end

-- Where the picture goes in the view: x, y, width, height (whole pixels).
function view:placement()
    local vw, vh = self.size()
    local s = self:cur_scale()
    local dw = math.max(1, math.floor(self.iw * s + 0.5))
    local dh = math.max(1, math.floor(self.ih * s + 0.5))
    return math.floor(vw / 2 - self.cx * s + 0.5), math.floor(vh / 2 - self.cy * s + 0.5), dw, dh
end

return view
