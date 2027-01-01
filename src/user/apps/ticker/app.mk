# src/user/apps/ticker/app.mk - this app's own build settings (included by
# src/user/Makefile): libdaemon's header.
$(BUILD_DIR)/app/apps/ticker/%.o: APP_CFLAGS += $(DAEMON_CFLAGS)
