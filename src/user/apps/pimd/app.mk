# src/user/apps/pimd: reminders and synchronising of calendars (docs/pim.md).
APP_LIBS_pimd := $(PIM_LIBS)
$(BUILD_DIR)/app/apps/pimd/%.o: APP_CFLAGS += $(PIM_CFLAGS)
