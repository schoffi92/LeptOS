/*
 * hwreportdlg - Settings > Hardware Report: hwreport from the desktop.
 *
 * Says what the report is for and where it goes, then runs
 * `sudo /sbin/hwreport` (lib/rootrun: the password dialog) and shows where
 * it was written, or why not. The report goes onto the first USB stick
 * with a FAT volume, so the window asks for one first.
 */

#include <errno.h>
#include <stdio.h>
#include <string.h>

#include "gfx.h"
#include "libintl.h"
#include "rootrun.h"

#define _(s) gettext(s)

int main(void)
{
    textdomain("hwreportdlg");
    if (gfx_message("info", "okcancel",
                    _("A report on this computer's hardware: the processor, the memory, the "
                      "PCI devices with the LeptOS driver of each, the ACPI tables and the "
                      "kernel log.\n\nIt helps to find out why LeptOS does not work well on "
                      "a PC. It goes onto a USB stick (FAT): put one in, then OK.\n\nIt "
                      "takes an administrator's password.")) != 0)
        return 0;

    static char out[4096];
    char *argv[] = { "/sbin/hwreport", NULL };
    int r = root_run(argv, out, sizeof out);
    const char *at = strstr(out, "hwreport: written to ");
    if (r == 0 && at) {
        char path[320];
        size_t n = strcspn(at + 21, "\r\n");
        snprintf(path, sizeof path, "%.*s", (int)n, at + 21);
        char msg[600];
        snprintf(msg, sizeof msg, _("The report is in %s.\n\nEject the stick before you pull "
                                    "it out (the Files window, or Settings > Disks)."), path);
        gfx_info(msg);
        return 0;
    }
    char msg[1200];
    if (r < 0)
        snprintf(msg, sizeof msg, _("Could not run sudo: %s."), strerror(errno));
    else if (r == 1)
        return 0;                       /* sudo refused or cancelled: it has said so */
    else {
        const char *why = strstr(out, "hwreport: ");
        snprintf(msg, sizeof msg, "%s\n\n%.900s", _("No report was written."),
                 why ? why + 10 : out);
    }
    gfx_error(msg);
    return 1;
}
