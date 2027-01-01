# src/user/mk/sheet.mk (included by src/user/Makefile).
#
#   SHEET_LIB       lib/sheet: spreadsheets without a window: cells, formulas,
#                   formats, undo, XLSX, ODS and CSV files
#                   (docs/sheet.md); its files need lib/office
# -fPIC: one archive for libsheet.so (mk/sharedlibs.mk) and for static
# programs.
SHEET_DIR      := lib/sheet
SHEET_LIB      := $(BUILD_DIR)/app/lib/libsheet.a
SHEET_CFLAGS   := -I$(SHEET_DIR)
SHEET_OBJS     := $(patsubst $(SHEET_DIR)/%.c,$(BUILD_DIR)/app/lib/sheet/%.o,$(wildcard $(SHEET_DIR)/*.c))
SHEET_LIBS     := $(SHEET_LIB) $(OFFICE_LIBS)

$(BUILD_DIR)/app/lib/sheet/%.o: $(SHEET_DIR)/%.c $(wildcard $(SHEET_DIR)/*.h) $(OFFICE_DIR)/officefile.h Makefile mk/sheet.mk
	@mkdir -p $(dir $@)
	$(CC) $(APP_CFLAGS) $(SHEET_CFLAGS) -I$(OFFICE_DIR) -D_GNU_SOURCE -fPIC -c $< -o $@
$(SHEET_LIB): $(SHEET_OBJS)
	$(AR) rcs $@.new $^
	mv $@.new $@
