# src/user/apps/pimtest: libpim, calendars and contacts (docs/pim.md).
APP_LIBS_pimtest := $(PIM_LIBS)
$(BUILD_DIR)/app/apps/pimtest/%.o: APP_CFLAGS += $(PIM_CFLAGS)
