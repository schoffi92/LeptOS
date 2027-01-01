# src/user/apps/awk/app.mk - this app's own build settings (included by
# src/user/Makefile, after the libraries).
#
# /bin/awk is the One True AWK (third_party/awk, unmodified). As upstream's
# makefile: bison makes the parser from awkgram.y, and maketab, a program of
# the build machine, makes the table of functions (proctab.c) from the
# parser's token numbers.
HOSTCC    ?= gcc
AWK_DIR   := $(THIRD_PARTY)/awk
AWK_GEN   := $(BUILD_DIR)/app/awk
AWK_NAMES := b lex lib main parse run tran
AWK_OBJS  := $(AWK_NAMES:%=$(AWK_GEN)/%.o) $(AWK_GEN)/awkgram.tab.o $(AWK_GEN)/proctab.o
# -funsigned-char: awk looks characters up in the ctype tables by plain char,
# negative for UTF-8 otherwise (on ARM, where awk runs too, it is unsigned).
AWK_CFLAGS := -funsigned-char -Wno-char-subscripts -include apps/awk/mb.h -I$(AWK_DIR) -I$(AWK_GEN) -Wno-unused-parameter -Wno-sign-compare -Wno-implicit-fallthrough

$(AWK_GEN)/awkgram.tab.c: $(AWK_DIR)/awkgram.y
	@mkdir -p $(dir $@)
	bison -d -o $@ $<
$(AWK_GEN)/awkgram.tab.h: $(AWK_GEN)/awkgram.tab.c ;
$(AWK_GEN)/maketab: $(AWK_DIR)/maketab.c $(AWK_DIR)/awk.h $(AWK_DIR)/proto.h $(AWK_GEN)/awkgram.tab.h
	$(HOSTCC) -I$(AWK_DIR) -I$(AWK_GEN) $< -o $@
$(AWK_GEN)/proctab.c: $(AWK_GEN)/maketab
	$(AWK_GEN)/maketab $(AWK_GEN)/awkgram.tab.h > $@.new
	mv $@.new $@
$(AWK_NAMES:%=$(AWK_GEN)/%.o): $(AWK_GEN)/%.o: $(AWK_DIR)/%.c $(AWK_GEN)/awkgram.tab.h apps/awk/app.mk
	$(CC) $(APP_CFLAGS) $(AWK_CFLAGS) -c $< -o $@
$(AWK_GEN)/awkgram.tab.o $(AWK_GEN)/proctab.o: $(AWK_GEN)/%.o: $(AWK_GEN)/%.c $(AWK_GEN)/awkgram.tab.h apps/awk/app.mk
	$(CC) $(APP_CFLAGS) $(AWK_CFLAGS) -c $< -o $@
APP_FIRST_awk := $(AWK_OBJS)
