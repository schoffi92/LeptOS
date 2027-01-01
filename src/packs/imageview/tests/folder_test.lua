-- folder_test: src/folder.lua, the Image Viewer's files (lua --test /apps/imageview)
local test = require "test"
local folder = require "folder"

test.case("which names are pictures", function()
    test.ok(folder.is_picture("a.png") and folder.is_picture("B.JPG") and folder.is_picture("c.webp"))
    test.ok(not folder.is_picture("notes.txt") and not folder.is_picture("png") and not folder.is_picture("a.png.bak"))
end)

test.case("paths", function()
    test.eq(folder.dirname("/home/jack/a.png"), "/home/jack")
    test.eq(folder.dirname("a.png"), ".")
    test.eq(folder.basename("/home/jack/a.png"), "a.png")
    test.eq(folder.absolute("a.png", "/home/jack"), "/home/jack/a.png")
    test.eq(folder.absolute("a.png", "/"), "/a.png")
    test.eq(folder.absolute("/x/a.png", "/home"), "/x/a.png")
end)

test.case("a folder's pictures, as Files sorts them", function()
    local list = folder.pictures("/p", {
        { name = "b.png", size = 2 }, { name = "A.png", size = 1 }, { name = "c.txt" },
        { name = "d.gif", dir = true }, { name = "a.png", size = 3 },
    })
    local names = {}
    for i, f in ipairs(list) do names[i] = f.name end
    test.eq(names, { "A.png", "a.png", "b.png" })
    test.eq(list[1], { path = "/p/A.png", name = "A.png", size = 1 })
end)

test.case("pictures in /", function()
    test.eq(folder.pictures("/", { { name = "x.bmp" } })[1].path, "/x.bmp")
end)

test.case("sizes for people", function()
    test.eq(folder.human(nil), "")
    test.eq(folder.human(512), "512 B")
    test.eq(folder.human(1536), "1.5 KB")
    test.eq(folder.human(2 * 1024 * 1024), "2.0 MB")
end)
