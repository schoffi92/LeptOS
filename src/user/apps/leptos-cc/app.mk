# src/user/apps/leptos-cc/app.mk - this app's own build settings (included
# by src/user/Makefile, after the libraries).
#
# /bin/leptos-cc links programs with the libraries they use, looked for in
# the devkit's order (SHLIB_LINK_ORDER, mk/libversions.mk).
$(BUILD_DIR)/app/apps/leptos-cc/%.o: APP_CFLAGS += -DLINK_ORDER='"$(SHLIB_LINK_ORDER)"'
$(BUILD_DIR)/app/apps/leptos-cc/leptos-cc.o: ../../mk/libversions.mk
