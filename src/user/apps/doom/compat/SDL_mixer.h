/*
 * Empty stand-in for SDL_mixer.h.
 *
 * The upstream engine's i_sound.c includes <SDL_mixer.h> whenever sound is
 * enabled (FEATURE_SOUND), though it uses nothing from it: the real sound
 * code is the platform's DG_sound_module (apps/doom/sound.c). LeptOS has no
 * SDL, and the engine stays unmodified, so the build finds this file first.
 */
#pragma once
