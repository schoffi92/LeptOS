# src/user/apps/fwset/app.mk - this app's own build settings (included by
# src/user/Makefile, after the libraries).
#
# The Firewall panel: its rule and blocks forms beside fwset.ui are
# compiled in too.
$(BUILD_DIR)/app/apps/fwset/fwset.o: $(BUILD_DIR)/apps/fwset/rule_ui.c $(BUILD_DIR)/apps/fwset/blocks_ui.c
