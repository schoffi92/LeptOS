# src/user/apps/printd: a session's print queue (docs/printing.md).
APP_LIBS_printd := $(PRINT_LIBS)
$(BUILD_DIR)/app/apps/printd/%.o: APP_CFLAGS += $(PRINT_CFLAGS)
