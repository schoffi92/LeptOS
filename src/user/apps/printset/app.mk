# src/user/apps/printset: Settings, Printers (docs/printing.md).
APP_LIBS_printset := $(PRINT_LIBS)
$(BUILD_DIR)/app/apps/printset/%.o: APP_CFLAGS += $(PRINT_CFLAGS) $(MGF_CFLAGS)
