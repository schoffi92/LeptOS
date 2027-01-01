# src/user/apps/lua/app.mk - this app's own build settings (included by
# src/user/Makefile, after the libraries).
#
# gfx.loadimage decodes with libimage.so (lib/image.h): PNG, JPEG, GIF, BMP,
# TGA, PNM and WebP. audio.load decodes with libaudiodec.so (lib/audiodec.h):
# WAV, MP3, FLAC and Ogg Vorbis. audio.radio streams with libcurl.so.
APP_LIBS_lua := $(IMAGE_LIBS) $(AUDIODEC_LIBS) $(CURL_LIB) $(ZLIB_LIB)

# require "mgf" (luamgf.c): MGF, the widget toolkit (libmgf.so, lib/mgf/mgf.h).
# require "game" (luagame.c): libgame (libgame.so, lib/game/lgame.h).
# require "daemon" (luadaemon.c): libdaemon (libdaemon.so, lib/daemon/ldaemon.h).
$(BUILD_DIR)/app/apps/lua/%.o: APP_CFLAGS += $(MGF_CFLAGS) $(GAME_CFLAGS) $(DAEMON_CFLAGS)

# require "app" and require "test" (luaapp.c) are apps/lua/app.lua and
# test.lua, compiled in as C strings.
$(BUILD_DIR)/apps/lua/%_lua.c: apps/lua/%.lua ../../tools/lua2c.sh
	@mkdir -p $(dir $@)
	sh ../../tools/lua2c.sh $< $*_lua > $@
$(BUILD_DIR)/app/apps/lua/luaapp.o: $(BUILD_DIR)/apps/lua/app_lua.c $(BUILD_DIR)/apps/lua/test_lua.c

# The boot test's Lua C module (src/packs/tests/luacmod/cmod.c): PIC,
# linked against liblua.so and libc.so as any module is (devkit:
# leptos-cc -shared). The tests pack ships it as lib/lua/cmod.so.
LUA_CMOD_TEST := $(BUILD_DIR)/luacmod/cmod.so
$(BUILD_DIR)/luacmod/cmod.o: ../packs/tests/luacmod/cmod.c
	@mkdir -p $(dir $@)
	$(CC) $(APP_CFLAGS) -fPIC -I$(LUA_DIR) -c $< -o $@
$(LUA_CMOD_TEST): $(BUILD_DIR)/luacmod/cmod.o $(BUILD_DIR)/liblua.so $(BUILD_DIR)/libc.so
	$(LD) $(SO_LDFLAGS) -o $@ $< $(BUILD_DIR)/liblua.so $(BUILD_DIR)/libc.so $(LIBGCC)
all: $(LUA_CMOD_TEST)
