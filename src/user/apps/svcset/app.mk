# src/user/apps/svcset/app.mk - this app's own build settings (included by
# src/user/Makefile, after the libraries).
#
# The Daemons panel: its log window's form beside svcset.ui is compiled in
# too.
$(BUILD_DIR)/app/apps/svcset/svcset.o: $(BUILD_DIR)/apps/svcset/log_ui.c
