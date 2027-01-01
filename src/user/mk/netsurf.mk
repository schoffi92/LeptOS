# src/user/mk/netsurf.mk (included by src/user/Makefile).
#
# NetSurf 3.11, the browser itself (third_party/netsurf/netsurf, unmodified):
# the core (content, desktop, utils) and the framebuffer frontend, built the
# way its Makefiles build the "framebuffer" target with curl, GIF, BMP, PNG,
# JPEG, the public suffix list and utf8proc, FreeType fonts and no
# JavaScript. One archive, main() included (frontends/framebuffer/gui.c).
# Uses netsurf-libs, png, jpeg and freetype (included before this); our
# side, the app apps/netsurf, links it (apps/netsurf/app.mk).
NSB      := $(NS_DIR)/netsurf
NSB_OUT  := $(BUILD_DIR)/app/lib/netsurf
NSB_GEN  := $(NSB_OUT)/gen
NSB_LIB  := $(NSB_OUT)/libnetsurf.a
NSB_DIRS := content content/fetchers content/fetchers/about content/fetchers/file content/handlers/css \
            content/handlers/html content/handlers/image content/handlers/javascript \
            content/handlers/javascript/none content/handlers/text desktop frontends/framebuffer \
            frontends/framebuffer/fbtk utils utils/http utils/nsurl
# Left out, as upstream leaves them out of this build: the disc cache, the
# JavaScript engine's glue, the image formats not built (JPEG XL, RISC OS
# sprites, SVG, video), the built-in bitmap font (FreeType draws the
# text) and the unused search code.
NSB_SKIP := content/fs_backing_store.c content/handlers/javascript/content.c \
            $(addprefix content/handlers/image/,jpegxl.c nssprite.c rsvg.c rsvg246.c svg.c \
                                                video.c) \
            frontends/framebuffer/font_internal.c frontends/framebuffer/fb_search.c
NSB_SRCS := $(filter-out $(addprefix $(NSB)/,$(NSB_SKIP)),$(foreach d,$(NSB_DIRS),$(wildcard $(NSB)/$(d)/*.c)))
# Its images (toolbar icons, pointers, the throbber) become C source, by
# upstream's tools/convert_image built for the build machine. name:file, as frontends/framebuffer/Makefile lists them.
NSB_RES     := $(NSB)/frontends/framebuffer/res
NSB_IMAGES  := left_arrow:icons/back.png right_arrow:icons/forward.png reload:icons/reload.png \
               stop_image:icons/stop.png history_image:icons/history.png \
               left_arrow_g:icons/back_g.png right_arrow_g:icons/forward_g.png reload_g:icons/reload_g.png \
               stop_image_g:icons/stop_g.png history_image_g:icons/history_g.png \
               scrolll:icons/scrolll.png scrollr:icons/scrollr.png scrollu:icons/scrollu.png \
               scrolld:icons/scrolld.png osk_image:icons/osk.png \
               pointer_image:pointers/default.png hand_image:pointers/point.png \
               caret_image:pointers/caret.png menu_image:pointers/menu.png \
               progress_image:pointers/progress.png move_image:pointers/move.png \
               $(foreach n,0 1 2 3 4 5 6 7 8,throbber$(n):../../gtk/res/throbber/throbber$(n).png)
NSB_IMAGE_SRCS := $(foreach i,$(NSB_IMAGES),$(NSB_GEN)/image-$(word 1,$(subst :, ,$(i))).c)
NSB_GEN_SRCS   := $(NSB_IMAGE_SRCS)
NSB_OBJS := $(patsubst $(NSB)/%.c,$(NSB_OUT)/%.o,$(NSB_SRCS)) $(NSB_GEN_SRCS:.c=.o)
# Resources are looked for in ~/.netsurf, $NETSURFRES, then the pack's.
NSB_RESPATH := $${HOME}/.netsurf/:$${NETSURFRES}:/apps/netsurf/share/netsurf
# Fonts: the DejaVu files in /usr/share/font, by upstream's default names. A
# style with no file (sans oblique, mono bold, ...) falls back to the plain
# face of its family, and cursive and fantasy to sans.
NSB_FONTS := '-DNETSURF_FB_FONTPATH="/usr/share/font"' \
             '-DNETSURF_FB_FONT_SANS_SERIF="DejaVuSans.ttf"' \
             '-DNETSURF_FB_FONT_SANS_SERIF_BOLD="DejaVuSans-Bold.ttf"' \
             '-DNETSURF_FB_FONT_SANS_SERIF_ITALIC="DejaVuSans-Oblique.ttf"' \
             '-DNETSURF_FB_FONT_SANS_SERIF_ITALIC_BOLD="DejaVuSans-BoldOblique.ttf"' \
             '-DNETSURF_FB_FONT_SERIF="DejaVuSerif.ttf"' '-DNETSURF_FB_FONT_SERIF_BOLD="DejaVuSerif-Bold.ttf"' \
             '-DNETSURF_FB_FONT_MONOSPACE="DejaVuSansMono.ttf"' \
             '-DNETSURF_FB_FONT_MONOSPACE_BOLD="DejaVuSansMono-Bold.ttf"' \
             '-DNETSURF_FB_FONT_CURSIVE="Comic_Sans_MS.ttf"' '-DNETSURF_FB_FONT_FANTASY="Impact.ttf"'
NSB_CFLAGS := -std=c99 -I$(NSB) -I$(NSB)/include -I$(NSB_GEN) -I$(NSB)/frontends -I$(NSB)/content/handlers \
              -Ilib/netsurf $(NS_CFLAGS) $(call NS_INC,libnsfb) $(PNG_CFLAGS) $(JPEG_CFLAGS) $(WEBP_CFLAGS) \
              -Dnsframebuffer -Dsmall -DWITH_CURL -DWITH_BMP -DWITH_GIF -DWITH_PNG -DWITH_JPEG -DWITH_WEBP \
              -DWITH_NSPSL -DWITH_UTF8PROC \
              -DLIBICONV_PLUG -DSTMTEXPR=1 \
              '-DNETSURF_UA_FORMAT_STRING="Mozilla/5.0 (%s) NetSurf/%d.%d"' \
              '-DNETSURF_HOMEPAGE="about:welcome"' -DNETSURF_LOG_LEVEL=WARNING \
              '-DNETSURF_BUILTIN_LOG_FILTER="(level:WARNING)"' \
              '-DNETSURF_BUILTIN_VERBOSE_FILTER="(level:VERBOSE)"' \
              '-DNETSURF_FB_RESPATH="$(NSB_RESPATH)"' $(NSB_FONTS) $(FT_CFLAGS) -DFB_USE_FREETYPE \
              -D_POSIX_C_SOURCE=200809L -D_XOPEN_SOURCE=700 -D_BSD_SOURCE -D_DEFAULT_SOURCE \
              $(NS_WARN) -Wno-unused-function -Wno-missing-braces -Wno-attribute-warning -Wno-cpp
# (-Wno-attribute-warning: curl's type checks flag a few curl_easy_setopt
# calls given an int constant where a long is read. On x86-64 those travel
# in registers, zero-extended: libcurl reads the right value. -Wno-cpp: the
# one #warning, in jpeg.c, recommends libjpeg-turbo over IJG libjpeg.)
NSB_HOST := $(NSB_OUT)/tools
# The Messages the frontend reads: the English, framebuffer part of
# resources/FatMessages, by upstream's tools/split-messages. And one for
# each other language FatMessages has that LeptOS speaks (no Hungarian
# upstream), with English where a message is missing; NetSurf takes
# <respath>/<lang>/Messages when LANG names that language.
NSB_MESSAGES := $(NSB_GEN)/Messages
NSB_LANGS    := de fr
NSB_MESSAGES_LANG := $(foreach l,$(NSB_LANGS),$(NSB_GEN)/$(l)/Messages)

# Its sources include <dom/bindings/hubbub/parser.h>, staged by
# mk/netsurf-libs.mk (NS_HEADERS): order-only, so a clean parallel build
# stages it first.
$(NSB_OUT)/%.o: $(NSB)/%.c Makefile mk/netsurf.mk | $(PNG_CONF) $(NS_HEADERS)
	@mkdir -p $(dir $@)
	$(CC) $(APP_CFLAGS) $(NSB_CFLAGS) -c $< -o $@
$(NSB_GEN_SRCS:.c=.o): %.o: %.c Makefile mk/netsurf.mk
	$(CC) $(APP_CFLAGS) $(NSB_CFLAGS) -c $< -o $@
$(NSB_LIB): $(NSB_OBJS)
	$(AR) rcs $@.new $^
	mv $@.new $@

# Its build-machine tools, as upstream builds them (convert_image reads PNG
# with the build machine's libpng; split-messages uses its zlib).
$(NSB_HOST)/convert_image: $(NSB)/tools/convert_image.c
	@mkdir -p $(dir $@)
	cc -O2 -o $@ $< -lpng
$(NSB_HOST)/split-messages: $(NSB)/tools/split-messages.c
	@mkdir -p $(dir $@)
	cc -O2 -I$(NSB) -o $@ $< -lz
$(NSB_IMAGE_SRCS): $(NSB_GEN)/image-%.c: $(NSB_HOST)/convert_image
	@mkdir -p $(dir $@)
	$(NSB_HOST)/convert_image $(NSB_RES)/$(word 2,$(subst :, ,$(filter $*:%,$(NSB_IMAGES)))) $@ $*
$(NSB_MESSAGES): $(NSB)/resources/FatMessages $(NSB_HOST)/split-messages
	@mkdir -p $(dir $@)
	$(NSB_HOST)/split-messages -l en -p fb -f messages -o $@ $<
$(NSB_MESSAGES_LANG): $(NSB_GEN)/%/Messages: $(NSB)/resources/FatMessages $(NSB_HOST)/split-messages
	@mkdir -p $(dir $@)
	$(NSB_HOST)/split-messages -l $* -d en -p fb -f messages -o $@ $<
