#pragma once

/*
 * The user's volumes: the master volume and the app volumes (see
 * <rat/audio.h>), kept in <LOCALAPPDATA>/volumemixer -- ~/.config/volumemixer
 * when the session did not set LOCALAPPDATA. The tray applies them at login;
 * the tray and the volume mixer (volumemixerdlg) save them.
 *
 * The file is key=value lines, volumes 0..256 (256 = 100%):
 *
 *     # Volumes (written by the tray and the volume mixer).
 *     master=192
 *     app.doom-music=128
 *
 * An app at 256 is not written: the file holds only what the user changed.
 * Native programs only (it finds the home directory with user_home()).
 */

#include <stddef.h>
#include <stdint.h>
#include <rat/audio.h>

struct volume_app {
    char     name[AUDIO_NAME_MAX];
    uint32_t volume;
};

struct volumes {
    uint32_t master;
    int count;
    struct volume_app app[AUDIO_APPS_MAX];
};

/* The file's path. Returns 1, or 0 if there is no home to put it in. */
int volumes_path(char *path, size_t psz);

/* Master at unity, no app volumes. */
void volumes_defaults(struct volumes *v);

/* The defaults, then what `path` sets. 0, or a negative RAT_E* if the file
   could not be read (`v` still holds the defaults). */
int volumes_load(const char *path, struct volumes *v);

/* Write `v` to `path` (its directory is created). 0 or a negative RAT_E*. */
int volumes_save(const char *path, const struct volumes *v);

/* A name's volume in `v` (unity if it has none), and setting one (unity
   forgets it). Setting returns 0, or RAT_EFULL when AUDIO_APPS_MAX names
   already have one. */
uint32_t volumes_get_app(const struct volumes *v, const char *name);
int volumes_set_app(struct volumes *v, const char *name, uint32_t volume);

/* Make audiod play by `v`: everything back to unity first (no volumes
   left over from someone else's session), then the master and each app. */
int volumes_apply(const struct volumes *v);

/* Change one value in the saved file: load it, set, save. For a program
   that changed audiod itself (the tray's master slider) and keeps no copy. */
int volumes_save_master(uint32_t master);
int volumes_save_app(const char *name, uint32_t volume);
