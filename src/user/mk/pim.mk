# src/user/mk/pim.mk (included by src/user/Makefile).
#
#   PIM_LIB         lib/pim: calendars and contacts: iCalendar, vCard, events
#                   that repeat, the copy kept here, CalDAV and CardDAV
#                   (docs/pim.md); servers need libcurl, their answers expat
# -fPIC: one archive for libpim.so (mk/sharedlibs.mk) and for static
# programs.
PIM_DIR        := lib/pim
PIM_LIB        := $(BUILD_DIR)/app/lib/libpim.a
PIM_CFLAGS     := -I$(PIM_DIR)
PIM_OBJS       := $(patsubst $(PIM_DIR)/%.c,$(BUILD_DIR)/app/lib/pim/%.o,$(wildcard $(PIM_DIR)/*.c))
PIM_LIBS       := $(PIM_LIB) $(CURL_LIB) $(EXPAT_LIB) $(NET_LIB) $(ZLIB_LIB)

$(BUILD_DIR)/app/lib/pim/%.o: $(PIM_DIR)/%.c $(wildcard $(PIM_DIR)/*.h) lib/tz.h Makefile mk/pim.mk
	@mkdir -p $(dir $@)
	$(CC) $(APP_CFLAGS) $(PIM_CFLAGS) $(EXPAT_CFLAGS) -D_GNU_SOURCE -fPIC -c $< -o $@
$(PIM_LIB): $(PIM_OBJS)
	$(AR) rcs $@.new $^
	mv $@.new $@
