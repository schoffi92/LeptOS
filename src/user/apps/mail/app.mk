# src/user/apps/mail/app.mk - this app's own build settings (included by
# src/user/Makefile, after the libraries): libmail.so, liboffice.so (which
# sets HTML mail), MGF, and libpim.so (the contacts).
APP_LIBS_mail := $(MAIL_LIBS) $(OFFICE_LIBS) $(PIM_LIBS)
$(BUILD_DIR)/app/apps/mail/%.o: APP_CFLAGS += $(MAIL_CFLAGS) $(OFFICE_CFLAGS) $(MGF_CFLAGS) $(PIM_CFLAGS)
