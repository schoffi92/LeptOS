-- folder.lua - the Image Viewer's files: which names are pictures, paths,
-- a folder's pictures in Files' order, sizes for people.
--
--   local folder = require "folder"
--   folder.is_picture("a.JPG")       --> true
--   folder.pictures("/home/jack")    --> { { path =, name =, size = }, ... }

local sys = require "sys"

local folder = {}

folder.EXTS = { png = true, jpg = true, jpeg = true, jpe = true, gif = true, bmp = true, tga = true,
                ppm = true, pgm = true, pnm = true, pbm = true, webp = true }
-- for gfx.openfile
folder.FILTER = ".png,.jpg,.jpeg,.gif,.bmp,.tga,.ppm,.pgm,.pnm,.webp"

function folder.ext(name) return (name:match("%.([^./]+)$") or ""):lower() end
function folder.is_picture(name) return folder.EXTS[folder.ext(name)] == true end
function folder.dirname(p) return p:match("^(.*)/[^/]*$") or "." end
function folder.basename(p) return p:match("([^/]*)$") end

-- p made absolute against cwd (the PWD, else the home folder, else /).
function folder.absolute(p, cwd)
    if p:sub(1, 1) == "/" then return p end
    cwd = cwd or os.getenv("PWD") or sys.home() or "/"
    return (cwd == "/" and "" or cwd) .. "/" .. p
end

function folder.is_dir(p) return sys.dir(p) ~= nil end

-- The pictures of a folder, sorted as Files sorts: without regard to case.
-- entries: what sys.dir(dir) gives (asked for if not given).
function folder.pictures(dir, entries)
    local list = {}
    for _k, e in ipairs(entries or sys.dir(dir) or {}) do
        if not e.dir and folder.is_picture(e.name) then
            list[#list + 1] = { path = (dir == "/" and "" or dir) .. "/" .. e.name, name = e.name, size = e.size }
        end
    end
    table.sort(list, function(a, b)
        local la, lb = a.name:lower(), b.name:lower()
        if la ~= lb then return la < lb end
        return a.name < b.name
    end)
    return list
end

-- 512 B, 1.5 KB, 2.0 MB ("" for nil)
function folder.human(bytes)
    if not bytes then return "" end
    if bytes < 1024 then return ("%d B"):format(bytes) end
    if bytes < 1024 * 1024 then return ("%.1f KB"):format(bytes / 1024) end
    return ("%.1f MB"):format(bytes / (1024 * 1024))
end

return folder
