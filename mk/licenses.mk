# mk/licenses.mk - the licence texts of other people's work: on the drive
# in /usr/share/licenses, and in the devkit's licenses/ (tools/mklicenses.sh
# has the table; docs/licenses.md explains).
LICENSE_DIR   := $(BUILD_DIR)/licenses
LICENSE_NAMES := $(shell sh tools/mklicenses.sh --names)
LICENSE_STAMP := $(LICENSE_DIR)/.stamp
# (A file of the table that changed: the ones in the repository's own folder,
# and any LICENSE or COPYING of third_party.)
$(LICENSE_STAMP): tools/mklicenses.sh mk/licenses.mk docs/licenses.md $(wildcard LICENSE src/licenses/* \
        $(foreach x,LICENSE* COPYING* LICENCE* copyright README.md,third_party/*/$(x) third_party/netsurf/*/$(x)))
	sh tools/mklicenses.sh --check
	sh tools/mklicenses.sh $(LICENSE_DIR)
	@touch $@
$(addprefix $(LICENSE_DIR)/,$(LICENSE_NAMES)): $(LICENSE_STAMP) ;
DRIVE_LICENSE_ARGS := $(foreach n,$(filter-out mingw-w64.txt,$(LICENSE_NAMES)),usr/share/licenses/$(n):0644=$(LICENSE_DIR)/$(n))
