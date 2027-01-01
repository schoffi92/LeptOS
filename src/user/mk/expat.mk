# src/user/mk/expat.mk (included by src/user/Makefile).
#
# expat 2.11.0 (unmodified): the XML parser, for the office documents.
# lib/expat holds the expat_config.h its configure would
# write. -fPIC (after APP_CFLAGS' -fno-pic): one archive serves static
# programs and libexpat.so (mk/sharedlibs.mk).
EXPAT_DIR    := $(THIRD_PARTY)/expat/lib
EXPAT_CFLAGS := -I$(EXPAT_DIR)
EXPAT_LIB    := $(BUILD_DIR)/app/lib/libexpat.a
# libexpat_la_SOURCES in expat's lib/Makefile.am, with the source of random
# bytes that expat_config.h names.
EXPAT_OBJS   := $(addprefix $(BUILD_DIR)/app/lib/expat/,$(addsuffix .o,xmlparse xmltok xmlrole xcs random_arc4random_buf))

$(BUILD_DIR)/app/lib/expat/%.o: $(EXPAT_DIR)/%.c lib/expat/expat_config.h Makefile mk/expat.mk
	@mkdir -p $(dir $@)
	$(CC) $(APP_CFLAGS) $(EXPAT_CFLAGS) -Ilib/expat -DHAVE_EXPAT_CONFIG_H -fPIC -c $< -o $@

$(EXPAT_LIB): $(EXPAT_OBJS)
	$(AR) rcs $@.new $^
	mv $@.new $@
