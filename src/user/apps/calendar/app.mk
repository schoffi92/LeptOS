# src/user/apps/calendar: Calendar (docs/pim.md): libpim, MGF, and what it
# shares with Contacts (lib/pimui, compiled in by share.c).
APP_LIBS_calendar := $(PIM_LIBS)
$(BUILD_DIR)/app/apps/calendar/%.o: APP_CFLAGS += $(PIM_CFLAGS) $(MGF_CFLAGS) -Ilib/pimui
$(BUILD_DIR)/app/apps/calendar/share.o: lib/pimui/pimui.c lib/pimui/pimui.h
