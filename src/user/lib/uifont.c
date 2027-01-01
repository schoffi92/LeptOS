#include "uifont.h"
#include "rat.h"
#include "fs.h"
#include "userdir.h"
#include "appearance.h"

int gfx_default_font(struct gfx_window *w, struct gfx_font *storage)
{
    char home[256];
    if (!user_home(home, sizeof(home)))
        return 0;
    char cfg[FS_PATH_MAX];
    rat_snprintf(cfg, sizeof(cfg), "%s/.config/appearance", home);

    struct appearance look;
    if (appearance_load(cfg, &look) != 0 || look.font[0] == '\0')
        return 0;
    if (gfx_load_font(look.font, storage) != 0)
        return 0;
    gfx_set_font(w, storage);
    return 1;
}
