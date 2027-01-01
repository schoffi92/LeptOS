# src/user/apps/userset/app.mk - this app's own build settings
# (included by src/user/Makefile, after the libraries).
#
# The Users window: lib/users.c (libsign.a) reads the accounts. Its small
# forms beside userset.ui (adduser, setpw, removeuser) are compiled in too.
APP_LIBS_userset := $(SIGN_LIB)
$(BUILD_DIR)/app/apps/userset/userset.o: $(BUILD_DIR)/apps/userset/adduser_ui.c \
    $(BUILD_DIR)/apps/userset/setpw_ui.c $(BUILD_DIR)/apps/userset/removeuser_ui.c
