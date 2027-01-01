# src/user/apps/netsurf/app.mk - this app's own build settings (included by
# src/user/Makefile, after the libraries).
#
# Our side of NetSurf: the surface (leptos_surface.c), built with libnsfb's
# internal headers, as upstream's surfaces are, and the theme wrappers.
#
# libnsfb's RAM surface holds every decoded image (frontends/framebuffer/
# bitmap.c). Like ours, it registers itself from a constructor, and nothing
# names it, so from the archive the linker would leave it out and every
# image would fail to appear: its object is linked in whole. And first:
# given no -f, the frontend takes the surface registered LAST (gui.c never
# updates fetype), so ours must register after it.
APP_FIRST_netsurf := $(NS_OUT)/libnsfb/src/surface/ram.o
APP_LIBS_netsurf := $(NSB_LIB) $(NS_libnsfb_LIB) $(NS_LIBS) $(CURL_LIB) $(PNG_LIB) $(JPEG_LIB) $(FT_LIB) \
                    $(WEBP_LIB) $(SHARPYUV_LIB) $(ZLIB_LIB)
$(BUILD_DIR)/netsurf.elf: | $(NSB_MESSAGES) $(NSB_MESSAGES_LANG)    # made with it: the pack takes both
# The toolbar, status bar and scrollbars take the theme's colours: each fbtk
# call that passes colours goes through apps/netsurf/leptos_theme.c first,
# so NetSurf's own sources stay unmodified.
NS_WRAPPED := window fill hscroll vscroll bitmap button text text_button writable_text
$(BUILD_DIR)/netsurf.elf: private DYN_LDFLAGS += $(foreach f,$(NS_WRAPPED),--wrap=fbtk_create_$(f))
# Keys type characters in the session's keyboard layout, not fbtk's US one:
# fbtk_keycode_to_ucs4 goes through apps/netsurf/leptos_text.c.
$(BUILD_DIR)/netsurf.elf: private DYN_LDFLAGS += --wrap=fbtk_keycode_to_ucs4
# It walks fbtk's widget tree when the theme changes: fbtk's own headers.
$(BUILD_DIR)/app/apps/netsurf/leptos_theme.o: APP_CFLAGS += -I$(NSB)/include -I$(NSB)/frontends
$(BUILD_DIR)/app/apps/netsurf/leptos_text.o: APP_CFLAGS += -I$(NSB) -I$(NSB)/include -I$(NSB)/frontends $(call NS_INC,libwapcaplet)
$(BUILD_DIR)/app/apps/netsurf/%.o: APP_CFLAGS += $(call NS_INC,libnsfb) -I$(NS_DIR)/libnsfb/src
