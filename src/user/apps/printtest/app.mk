# src/user/apps/printtest: checks of libprint, with a small printer of its own.
APP_LIBS_printtest := $(PRINT_LIBS)
$(BUILD_DIR)/app/apps/printtest/%.o: APP_CFLAGS += $(PRINT_CFLAGS)
