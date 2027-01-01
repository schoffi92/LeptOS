# src/user/apps/sheettest/app.mk - this app's own build settings (included
# by src/user/Makefile, after the libraries): libsheet.so.
APP_LIBS_sheettest := $(SHEET_LIBS)
$(BUILD_DIR)/app/apps/sheettest/%.o: APP_CFLAGS += $(SHEET_CFLAGS)
