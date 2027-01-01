# src/user/mk/daemon.mk (included by src/user/Makefile).
#
# libdaemon (lib/daemon: a daemon's loop, the daemon manager's events;
# ldaemon.h): -fPIC, into libdaemon.a, which mk/sharedlibs.mk makes
# /lib/libdaemon.so of, on libc.so alone.
DAEMON_LIB    := $(BUILD_DIR)/app/lib/libdaemon.a
DAEMON_SRC    := $(wildcard lib/daemon/*.c)
DAEMON_OBJ    := $(patsubst lib/daemon/%.c,$(BUILD_DIR)/app/lib/daemon/%.o,$(DAEMON_SRC))
DAEMON_CFLAGS := -Ilib/daemon

$(BUILD_DIR)/app/lib/daemon/%.o: lib/daemon/%.c lib/daemon/ldaemon.h Makefile mk/daemon.mk
	@mkdir -p $(dir $@)
	$(CC) $(APP_CFLAGS) -fPIC -c $< -o $@
$(DAEMON_LIB): $(DAEMON_OBJ)
	$(AR) rcs $@.new $^
	mv $@.new $@
