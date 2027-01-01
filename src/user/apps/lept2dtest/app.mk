# src/user/apps/lept2dtest/app.mk - this app's own build settings (included
# by src/user/Makefile, after the libraries): liblept2d.so, libtextlayout.so.
APP_LIBS_lept2dtest := $(TEXTLAYOUT_LIBS)
$(BUILD_DIR)/app/apps/lept2dtest/%.o: APP_CFLAGS += $(TEXTLAYOUT_CFLAGS)
