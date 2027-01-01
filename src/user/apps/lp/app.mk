# src/user/apps/lp: print files (docs/printing.md): libprint, libimage.
APP_LIBS_lp := $(PRINT_LIBS)
$(BUILD_DIR)/app/apps/lp/%.o: APP_CFLAGS += $(PRINT_CFLAGS) $(MGF_CFLAGS)
