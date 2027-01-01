# src/user/apps/tcc/app.mk - this app's own build settings (included by
# src/user/Makefile, after the libraries).
#
# tcc: TinyCC's driver on libtcc.so (mk/tcc.mk). Its headers come from
# the TinyCC tree and our config.h.
APP_LIBS_tcc := $(TCC_LIB)
$(BUILD_DIR)/app/apps/tcc/%.o: APP_CFLAGS += $(TCC_CFLAGS) $(TCC_WARN)
$(BUILD_DIR)/app/apps/tcc/driver.o: $(TCC_GEN)/tccdefs_.h
