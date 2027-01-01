# src/user/apps/links/app.mk - this app's own build settings (included by
# src/user/Makefile, after the libraries).
#
# Links links its own library (mk/links.mk).
APP_LIBS_links := $(LINKS_LIB)
