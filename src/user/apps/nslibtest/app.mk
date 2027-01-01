# src/user/apps/nslibtest/app.mk - this app's own build settings (included by
# src/user/Makefile, after the libraries).
#
# The test of NetSurf's libraries: built with them (NS_PROGRAM, mk/netsurf-libs.mk).
$(eval $(call NS_PROGRAM,nslibtest))
