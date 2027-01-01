# src/user/mk/mail.mk (included by src/user/Makefile).
#
#   MAIL_LIB        lib/mail: electronic mail: messages (MIME), IMAP, SMTP,
#                   the copy kept here (docs/mail.md); its connections need
#                   libtls
# -fPIC: one archive for libmail.so (mk/sharedlibs.mk) and for static
# programs.
MAIL_DIR       := lib/mail
MAIL_LIB       := $(BUILD_DIR)/app/lib/libmail.a
MAIL_CFLAGS    := -I$(MAIL_DIR)
MAIL_OBJS      := $(patsubst $(MAIL_DIR)/%.c,$(BUILD_DIR)/app/lib/mail/%.o,$(wildcard $(MAIL_DIR)/*.c))
MAIL_LIBS      := $(MAIL_LIB) $(NET_LIB)

$(BUILD_DIR)/app/lib/mail/%.o: $(MAIL_DIR)/%.c $(wildcard $(MAIL_DIR)/*.h) lib/tls.h Makefile mk/mail.mk
	@mkdir -p $(dir $@)
	$(CC) $(APP_CFLAGS) $(MAIL_CFLAGS) -D_GNU_SOURCE -fPIC -c $< -o $@
$(MAIL_LIB): $(MAIL_OBJS)
	$(AR) rcs $@.new $^
	mv $@.new $@
