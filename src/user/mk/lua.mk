# src/user/mk/lua.mk (included by src/user/Makefile).
#
# Lua: the interpreter as a library (everything but lua.c, the stand-alone
# program), unmodified third-party code built with the apps' flags. No
# LUA_USE_POSIX/LINUX (they would want _setjmp and flockfile):
# apps/lua/luaposix.h, forced in, gives Lua just popen for io.popen and
# wait statuses for os.execute. LUA_USE_DLOPEN alone: require loads C
# modules (.so) with dlopen (posix/dlfcn.c, the loader's).
LUA_DIR     := $(THIRD_PARTY)/lua
LUA_LIB     := $(BUILD_DIR)/app/lib/liblua.a
LUA_OBJS    := $(patsubst $(LUA_DIR)/%.c,$(BUILD_DIR)/app/lib/lua/%.o, \
                 $(filter-out $(LUA_DIR)/lua.c,$(wildcard $(LUA_DIR)/*.c)))
# Where require() looks: /lib/lua, then the working directory (Lua's own
# default is /usr/local/share/lua/5.5/). C modules only from /lib/lua
# (root's; a pack's own lib/lua/ goes before it, apps/lua/main.c): never
# the working directory, where anyone may have left a .so.
LUA_CFLAGS  := -D'LUA_PATH_DEFAULT="/lib/lua/?.lua;/lib/lua/?/init.lua;./?.lua;./?/init.lua"' \
               -D'LUA_CPATH_DEFAULT="/lib/lua/?.so"' -DLUA_USE_DLOPEN -include apps/lua/luaposix.h

# -fPIC (after APP_CFLAGS' -fno-pic): the same objects make liblua.a and
# liblua.so (mk/sharedlibs.mk).
$(BUILD_DIR)/app/lib/lua/%.o: $(LUA_DIR)/%.c Makefile mk/lua.mk apps/lua/luaposix.h
	@mkdir -p $(dir $@)
	$(CC) $(APP_CFLAGS) $(LUA_CFLAGS) -fPIC -c $< -o $@

$(LUA_LIB): $(LUA_OBJS)
	$(AR) rcs $@ $^
