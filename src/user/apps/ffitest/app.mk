# src/user/apps/ffitest/app.mk - this app's own build settings (included
# by src/user/Makefile, after the libraries).
#
# The libffi test: libffi.so. ffi.h is generated (mk/ffi.mk).
APP_LIBS_ffitest := $(FFI_LIB)
$(BUILD_DIR)/app/apps/ffitest/%.o: APP_CFLAGS += $(FFI_CFLAGS)
$(BUILD_DIR)/app/apps/ffitest/ffitest.o: $(FFI_HEADERS)
