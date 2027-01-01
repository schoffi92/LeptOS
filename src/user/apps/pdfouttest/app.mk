# src/user/apps/pdfouttest/app.mk - this app's own build settings (included
# by src/user/Makefile, after the libraries): libpdfout.so, and zlib to
# read what it wrote.
APP_LIBS_pdfouttest := $(PDFOUT_LIBS)
$(BUILD_DIR)/app/apps/pdfouttest/%.o: APP_CFLAGS += $(PDFOUT_CFLAGS) -I$(ZLIB_DIR)
