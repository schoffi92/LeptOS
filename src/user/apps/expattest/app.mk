# src/user/apps/expattest/app.mk - this app's own build settings (included
# by src/user/Makefile, after the libraries): libexpat.so.
APP_LIBS_expattest := $(EXPAT_LIB)
$(BUILD_DIR)/app/apps/expattest/%.o: APP_CFLAGS += $(EXPAT_CFLAGS)
