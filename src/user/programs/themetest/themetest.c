/*
 * themetest - a boot self-test for theme files (lib/theme.c) against the
 * installed themes in /usr/share/theme: all three listed, light.theme equal
 * to the built-in look, dark's chrome, and retro's names, colours, metrics,
 * icons (pixels, nearest size, fallbacks), the file-type icon choice, and
 * the refusals -- a codename that would leave the theme folder, and a
 * missing theme -- which must leave the built-in Light look in place.
 */

#include "rat.h"
#include "theme.h"
#include "appearance.h"

static struct theme t;
static int checks, failures;

static void check(int ok, const char *what)
{
    checks++;
    if (!ok) {
        failures++;
        rat_printf("themetest: FAIL %s\n", what);
    }
}

static struct theme builtin;

/* Bits: 1 light, 2 dark, 4 retro. */
static void saw(const char *codename, void *arg)
{
    int *seen = arg;
    if (!strcmp(codename, "light")) *seen |= 1;
    if (!strcmp(codename, "dark"))  *seen |= 2;
    if (!strcmp(codename, "retro")) *seen |= 4;
}

int main(uint64_t arg0, uint64_t arg1)
{
    (void)arg0;
    (void)arg1;

    /* Listing the folder lists the themes. */
    int seen = 0;
    check(theme_list(saw, &seen) >= 3 && seen == 7, "theme_list finds light, dark and retro");

    /* Light's file is the built-in look, value for value: the two copies
       (src/themes/light/theme.ini and lib/theme.c) must not drift apart. */
    theme_builtin(&builtin);
    check(theme_open(&t, "light") == 0 && t.path[0], "light.theme opens from its file");
    check(!strcmp(theme_name(&t), "Light"), "light's name is Light");
    int same_colors = 1, same_metrics = 1;
    for (int i = 0; i < THEME_C_COUNT; i++)
        if (theme_color(&t, i) != theme_color(&builtin, i)) {
            same_colors = 0;
            rat_printf("themetest:   light colour %d is %x, built in %x\n", i,
                       (unsigned)theme_color(&t, i), (unsigned)theme_color(&builtin, i));
        }
    for (int i = 0; i < THEME_M_COUNT; i++)
        if (theme_metric(&t, i) != theme_metric(&builtin, i)) same_metrics = 0;
    check(same_colors, "light.theme's colours are the built-in ones");
    check(same_metrics, "light.theme's metrics are the built-in ones");

    /* Dark: Light's dialogs, dark chrome. */
    check(theme_open(&t, "dark") == 0 && !strcmp(theme_name(&t), "Dark"), "dark.theme opens");
    check(theme_color(&t, THEME_C_PANEL) == 0x1E2A36 && theme_color(&t, THEME_C_BORDER) == 0x1A1A1A,
          "dark has dark chrome");
    check(theme_color(&t, THEME_C_WINDOW) == theme_color(&builtin, THEME_C_WINDOW),
          "dark keeps Light's dialogs");

    /* Names, colours and numbers. */
    check(theme_open(&t, "retro") == 0, "theme_open(retro)");
    check(!strcmp(theme_codename(&t), "retro"), "codename is retro");
    check(!strcmp(theme_name(&t), "Retro"), "name is Retro");
    check(!strcmp(theme_version(&t), "2027.1"), "version is 2027.1");
    check(theme_color(&t, THEME_C_WINDOW) == 0xFFFAEA, "window colour");
    check(theme_color(&t, THEME_C_DEFAULT_BUTTON) == 0x01C9AD, "default button colour");
    check(theme_metric(&t, THEME_M_OUTLINE) == 2, "outline metric");
    check(theme_metric(&t, THEME_M_TITLE_BUTTONS) == 1, "title_buttons metric");
    check(theme_color(&t, 9999) == 0 && theme_metric(&t, -1) == 0, "unknown ids give 0");

    /* Icons: real pixels, with clear and solid ones. */
    const struct theme_image *im = theme_icon(&t, THEME_I_FOLDER, 16);
    check(im && im->width == 16 && im->height == 16, "folder at 16 is 16x16");
    if (im) {
        int clear = 0, solid = 0;
        for (int i = 0; i < 16 * 16; i++) {
            if (im->rgba[i * 4 + 3] == 0) clear++;
            if (im->rgba[i * 4 + 3] == 255) solid++;
        }
        check(clear > 0 && solid > 0, "folder icon has clear and solid pixels");
    }
    im = theme_icon(&t, THEME_I_FOLDER, 40);
    check(im && im->width == 48, "a 40-pixel request gets the 48");
    im = theme_icon(&t, THEME_I_FOLDER, 20);
    check(im && im->width == 16, "a 20-pixel request gets the 16");
    check(theme_icon(&t, THEME_I_FOLDER, 16) == theme_icon(&t, THEME_I_FOLDER, 16),
          "an icon is read once and kept");
    check(theme_icon(&t, THEME_I_TRASH_FULL, 48) != 0, "trash_full is there");
    check(theme_icon(&t, 9999, 16) == 0, "an unknown icon is NULL");
    check(theme_icon_id("appman") == THEME_I_APPMAN && theme_icon_id("folder_open") ==
          THEME_I_FOLDER_OPEN && theme_icon_id("nosuch") < 0, "icons by name");
    check(theme_icon(&t, THEME_I_APPMAN, 48) != 0, "an app icon is there");
    check(theme_color(&t, THEME_C_CLOCK_BACKGROUND) == 0xFFF6D9, "Retro's clock is paper");

    /* Which icon a directory entry gets. */
    check(theme_file_icon_id("..", 1, 0) == THEME_I_FOLDER_OPEN, ".. is an open folder");
    check(theme_file_icon_id("trash", 1, 0) == THEME_I_TRASH, "trash is the trash");
    check(theme_file_icon_id("Report.PDF", 0, 0) == THEME_I_PDF, ".PDF is a pdf");
    check(theme_file_icon_id("photo.png", 0, 1) == THEME_I_IMAGE, "an image wins over exec");
    check(theme_file_icon_id("cat", 0, 1) == THEME_I_EXECUTABLE, "a program is executable");
    check(theme_file_icon_id("notes.txt", 0, 0) == THEME_I_FILE, "else a file");

    /* Refusals leave the built-in look. */
    check(theme_open(&t, "../etc/passwd") < 0, "a path codename is refused");
    check(!strcmp(theme_codename(&t), "light") &&
          theme_color(&t, THEME_C_WINDOW) == 0xEDEFF2, "...and leaves the built-in look");
    check(theme_open(&t, "nosuch") < 0, "a missing theme fails");
    check(theme_icon(&t, THEME_I_FOLDER, 16) == 0, "the built-in look has no icons");
    check(!theme_codename_ok("") && !theme_codename_ok("Retro") && theme_codename_ok("retro-2"),
          "codename rules");

    /* The appearance settings name a theme by codename. */
    struct appearance look;
    appearance_defaults(&look);
    check(!strcmp(look.theme_name, "dark") && look.reserved == 0, "appearance defaults to dark");
    check(appearance_set_theme(&look, "retro", 5) && !strcmp(look.theme_name, "retro"),
          "appearance takes retro");
    check(appearance_set_theme(&look, "solar", 5) && !strcmp(look.theme_name, "solar"),
          "appearance takes a theme it has never heard of");
    check(!appearance_set_theme(&look, "../x", 4) && !strcmp(look.theme_name, "solar"),
          "appearance refuses a path codename");

    if (failures) {
        rat_printf("themetest: %d of %d checks failed\n", failures, checks);
        return 1;
    }
    rat_printf("themetest: all %d checks passed\n", checks);
    return 0;
}
