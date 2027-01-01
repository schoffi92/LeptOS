# src/user/apps/docview/app.mk - this app's own build settings (included
# by src/user/Makefile, after the libraries): liboffice.so, libprint.so and MGF.
APP_LIBS_docview := $(OFFICE_LIBS) $(PRINT_LIBS)
$(BUILD_DIR)/app/apps/docview/%.o: APP_CFLAGS += $(OFFICE_CFLAGS) $(PRINT_CFLAGS) $(MGF_CFLAGS)
