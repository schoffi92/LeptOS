# src/user/mk/links.mk (included by src/user/Makefile).
#
# Links: the text-mode web browser, unmodified upstream (third_party/links),
# configured by lib/links/config.h. Not in APP_LIBS: only apps/links links
# it (apps/links/app.mk). The warnings switched off are upstream's style
# (unused parameters, signed/unsigned comparisons).
LINKS_DIR    := $(THIRD_PARTY)/links
LINKS_LIB    := $(BUILD_DIR)/app/lib/liblinks.a
LINKS_OBJS   := $(patsubst $(LINKS_DIR)/%.c,$(BUILD_DIR)/app/lib/links/%.o,$(wildcard $(LINKS_DIR)/*.c))
LINKS_CFLAGS := -Ilib/links -DHAVE_CONFIG_H -Wno-unused-parameter -Wno-sign-compare \
                -Wno-missing-field-initializers -Wno-implicit-fallthrough -Wno-unused-but-set-variable \
                -Wno-unused-value -Wno-unused-function

$(BUILD_DIR)/app/lib/links/%.o: $(LINKS_DIR)/%.c Makefile mk/links.mk lib/links/config.h
	@mkdir -p $(dir $@)
	$(CC) $(LINKS_CFLAGS) $(APP_CFLAGS) -c $< -o $@

$(LINKS_LIB): $(LINKS_OBJS)
	$(AR) rcs $@ $^
