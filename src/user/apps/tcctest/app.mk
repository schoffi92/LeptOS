# src/user/apps/tcctest/app.mk - this app's own build settings (included
# by src/user/Makefile, after the libraries).
#
# The TinyCC library test: libtcc.so.
APP_LIBS_tcctest := $(TCC_LIB)
$(BUILD_DIR)/app/apps/tcctest/%.o: APP_CFLAGS += -I$(TCC_DIR)
