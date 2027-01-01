# src/user/apps/contacts: Contacts (docs/pim.md): libpim, MGF, and what it
# shares with Calendar (lib/pimui, compiled in by share.c).
APP_LIBS_contacts := $(PIM_LIBS)
$(BUILD_DIR)/app/apps/contacts/%.o: APP_CFLAGS += $(PIM_CFLAGS) $(MGF_CFLAGS) -Ilib/pimui
$(BUILD_DIR)/app/apps/contacts/share.o: lib/pimui/pimui.c lib/pimui/pimui.h
