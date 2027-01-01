# src/user/mk/print.mk (included by src/user/Makefile).
#
#   PRINT_LIB       lib/print: printing: printers found and asked (mDNS,
#                   IPP), pages as PDF or PWG raster, the queue, the dialog
#                   (docs/printing.md); needs lept2d, pdfout, libcurl, MGF
# -fPIC: one archive for libprint.so (mk/sharedlibs.mk) and for static
# programs.
PRINT_DIR      := lib/print
PRINT_LIB      := $(BUILD_DIR)/app/lib/libprint.a
PRINT_CFLAGS   := $(PDFOUT_CFLAGS) -I$(PRINT_DIR)
PRINT_OBJS     := $(patsubst $(PRINT_DIR)/%.c,$(BUILD_DIR)/app/lib/print/%.o,$(wildcard $(PRINT_DIR)/*.c))
PRINT_LIBS     := $(PRINT_LIB) $(MGF_LIB) $(PDFOUT_LIBS) $(CURL_LIB) $(NET_LIB)

$(BUILD_DIR)/app/lib/print/%.o: $(PRINT_DIR)/%.c $(wildcard $(PRINT_DIR)/*.h) lib/mgf/mgf.h lib/lept2d/lept2d.h lib/pdfout/pdfout.h Makefile mk/print.mk
	@mkdir -p $(dir $@)
	$(CC) $(APP_CFLAGS) $(PRINT_CFLAGS) $(MGF_CFLAGS) $(CURL_CFLAGS) -fPIC -c $< -o $@
$(PRINT_LIB): $(PRINT_OBJS)
	$(AR) rcs $@.new $^
	mv $@.new $@
