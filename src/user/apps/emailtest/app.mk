# src/user/apps/emailtest/app.mk - this app's own build settings (included
# by src/user/Makefile, after the libraries): libmail.so.
APP_LIBS_emailtest := $(MAIL_LIBS)
$(BUILD_DIR)/app/apps/emailtest/%.o: APP_CFLAGS += $(MAIL_CFLAGS)
