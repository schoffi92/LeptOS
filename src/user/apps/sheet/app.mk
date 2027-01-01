# src/user/apps/sheet/app.mk - this app's own build settings (included by
# src/user/Makefile, after the libraries): libsheet.so, libpdfout.so, libprint.so and MGF.
APP_LIBS_sheet := $(SHEET_LIBS) $(PRINT_LIBS)
$(BUILD_DIR)/app/apps/sheet/%.o: APP_CFLAGS += $(SHEET_CFLAGS) $(OFFICE_CFLAGS) $(PRINT_CFLAGS) $(MGF_CFLAGS)
