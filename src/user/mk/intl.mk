# src/user/mk/intl.mk (included by src/user/Makefile).
#
# Message translation (lib/intl.c, lib/libintl.h: gettext, ngettext, ...;
# docs/localization.md). Native programs get it as part of lib/ anyway;
# for POSIX apps it is built here, with -DINTL_POSIX (getenv instead of
# rat_getenv), -fPIC, into libintl.a, and mk/sharedlibs.mk makes
# /lib/libintl.so of it. The build machine's copy is tools/intl-check
# (mk/tools.mk).
# lib/intlfmt.c (numbers, sizes, dates in the language's way) is part of it.
INTL_LIB := $(BUILD_DIR)/app/lib/libintl.a
INTL_OBJ := $(BUILD_DIR)/app/lib/intl/intl.o $(BUILD_DIR)/app/lib/intl/intlfmt.o

$(BUILD_DIR)/app/lib/intl/%.o: lib/%.c lib/libintl.h lib/userdir.h Makefile mk/intl.mk
	@mkdir -p $(dir $@)
	$(CC) $(APP_CFLAGS) -DINTL_POSIX -fPIC -c $< -o $@
$(INTL_LIB): $(INTL_OBJ)
	$(AR) rcs $@.new $^
	mv $@.new $@
