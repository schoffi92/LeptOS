# src/user/mk/lept2d.mk (included by src/user/Makefile, after freetype.mk
# and jpeg.mk).
#
# Our drawing libraries for the office apps (docs/lept2d.md):
#   LEPT2D_LIB      lib/lept2d: vector drawing, its fonts through FreeType
#   TEXTLAYOUT_LIB  lib/textlayout: paragraphs set into lines, on lept2d
#   PDFOUT_LIB      lib/pdfout: what is drawn with lept2d, as a PDF file
# -fPIC: one archive for the shared library (mk/sharedlibs.mk) and for
# static programs.
LEPT2D_DIR     := lib/lept2d
LEPT2D_LIB     := $(BUILD_DIR)/app/lib/liblept2d.a
LEPT2D_CFLAGS  := -I$(LEPT2D_DIR)
LEPT2D_OBJS    := $(patsubst $(LEPT2D_DIR)/%.c,$(BUILD_DIR)/app/lib/lept2d/%.o,$(wildcard $(LEPT2D_DIR)/*.c))
LEPT2D_LIBS    := $(LEPT2D_LIB) $(FT_LIB) $(PNG_LIB) $(ZLIB_LIB)
TEXTLAYOUT_DIR := lib/textlayout
TEXTLAYOUT_LIB := $(BUILD_DIR)/app/lib/libtextlayout.a
TEXTLAYOUT_CFLAGS := $(LEPT2D_CFLAGS) -I$(TEXTLAYOUT_DIR)
TEXTLAYOUT_OBJS := $(patsubst $(TEXTLAYOUT_DIR)/%.c,$(BUILD_DIR)/app/lib/textlayout/%.o,$(wildcard $(TEXTLAYOUT_DIR)/*.c))
TEXTLAYOUT_LIBS := $(TEXTLAYOUT_LIB) $(LEPT2D_LIBS)

$(BUILD_DIR)/app/lib/lept2d/%.o: $(LEPT2D_DIR)/%.c $(wildcard $(LEPT2D_DIR)/*.h) Makefile mk/lept2d.mk
	@mkdir -p $(dir $@)
	$(CC) $(APP_CFLAGS) $(LEPT2D_CFLAGS) $(FT_CFLAGS) -fPIC -c $< -o $@
$(LEPT2D_LIB): $(LEPT2D_OBJS)
	$(AR) rcs $@.new $^
	mv $@.new $@

$(BUILD_DIR)/app/lib/textlayout/%.o: $(TEXTLAYOUT_DIR)/%.c $(wildcard $(TEXTLAYOUT_DIR)/*.h) $(LEPT2D_DIR)/lept2d.h \
                                     Makefile mk/lept2d.mk
	@mkdir -p $(dir $@)
	$(CC) $(APP_CFLAGS) $(TEXTLAYOUT_CFLAGS) -fPIC -c $< -o $@
$(TEXTLAYOUT_LIB): $(TEXTLAYOUT_OBJS)
	$(AR) rcs $@.new $^
	mv $@.new $@

PDFOUT_DIR     := lib/pdfout
PDFOUT_LIB     := $(BUILD_DIR)/app/lib/libpdfout.a
PDFOUT_CFLAGS  := $(LEPT2D_CFLAGS) -I$(PDFOUT_DIR)
PDFOUT_OBJS    := $(patsubst $(PDFOUT_DIR)/%.c,$(BUILD_DIR)/app/lib/pdfout/%.o,$(wildcard $(PDFOUT_DIR)/*.c))
PDFOUT_LIBS    := $(PDFOUT_LIB) $(LEPT2D_LIBS) $(JPEG_LIB)

$(BUILD_DIR)/app/lib/pdfout/%.o: $(PDFOUT_DIR)/%.c $(wildcard $(PDFOUT_DIR)/*.h) $(LEPT2D_DIR)/lept2d.h \
                                 Makefile mk/lept2d.mk
	@mkdir -p $(dir $@)
	$(CC) $(APP_CFLAGS) $(PDFOUT_CFLAGS) $(JPEG_CFLAGS) -I$(ZLIB_DIR) -fPIC -c $< -o $@
$(PDFOUT_LIB): $(PDFOUT_OBJS)
	$(AR) rcs $@.new $^
	mv $@.new $@
