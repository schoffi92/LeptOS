# src/user/apps/officetest/app.mk - this app's own build settings (included
# by src/user/Makefile, after the libraries): liboffice.so.
APP_LIBS_officetest := $(OFFICE_LIBS)
$(BUILD_DIR)/app/apps/officetest/%.o: APP_CFLAGS += $(OFFICE_CFLAGS)
