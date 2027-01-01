# src/user/mk/office.mk (included by src/user/Makefile, after lept2d.mk,
# expat.mk and image.mk).
#
#   OFFICE_LIB      lib/office: DOCX and ODT files, read and set into pages;
#                   the archives and XML inside office files (docs/office.md)
# -fPIC: one archive for liboffice.so (mk/sharedlibs.mk) and for static
# programs.
OFFICE_DIR     := lib/office
OFFICE_LIB     := $(BUILD_DIR)/app/lib/liboffice.a
OFFICE_CFLAGS  := $(TEXTLAYOUT_CFLAGS) -I$(OFFICE_DIR)
OFFICE_OBJS    := $(patsubst $(OFFICE_DIR)/%.c,$(BUILD_DIR)/app/lib/office/%.o,$(wildcard $(OFFICE_DIR)/*.c))
OFFICE_LIBS    := $(OFFICE_LIB) $(TEXTLAYOUT_LIB) $(PDFOUT_LIBS) $(EXPAT_LIB) $(IMAGE_LIBS)

$(BUILD_DIR)/app/lib/office/%.o: $(OFFICE_DIR)/%.c $(wildcard $(OFFICE_DIR)/*.h) $(LEPT2D_DIR)/lept2d.h \
                                 $(TEXTLAYOUT_DIR)/textlayout.h $(PDFOUT_DIR)/pdfout.h lib/image.h Makefile mk/office.mk
	@mkdir -p $(dir $@)
	$(CC) $(APP_CFLAGS) $(OFFICE_CFLAGS) $(PDFOUT_CFLAGS) $(EXPAT_CFLAGS) -I$(ZLIB_DIR) -Ilib -fPIC -c $< -o $@
$(OFFICE_LIB): $(OFFICE_OBJS)
	$(AR) rcs $@.new $^
	mv $@.new $@
