/*
 * SDL_config.h for the simulator's Windows build of SDL 2 (mk/sim.mk,
 * SIM_HOST=windows): SDL's own Windows configuration, less what the
 * simulator does not use. simscreen needs a window, the keyboard, the
 * mouse, the clipboard and the software renderer; simsound needs sound
 * (DirectSound, else waveOut). No joysticks, haptics, sensors, GPU
 * renderers or OpenGL: none of their sources are built.
 */
#ifndef SIM_SDL_CONFIG_H
#define SIM_SDL_CONFIG_H

#include "SDL_config_windows.h"

#undef SDL_AUDIO_DRIVER_WASAPI

#undef SDL_JOYSTICK_DINPUT
#undef SDL_JOYSTICK_HIDAPI
#undef SDL_JOYSTICK_RAWINPUT
#undef SDL_JOYSTICK_VIRTUAL
#undef SDL_JOYSTICK_WGI
#undef SDL_JOYSTICK_XINPUT
#undef SDL_HAPTIC_DINPUT
#undef SDL_HAPTIC_XINPUT
#undef SDL_SENSOR_WINDOWS
#define SDL_JOYSTICK_DISABLED 1
#define SDL_HAPTIC_DISABLED   1
#define SDL_SENSOR_DISABLED   1
#define SDL_HIDAPI_DISABLED   1
#define SDL_JOYSTICK_DUMMY    1    /* (the subsystems' empty drivers) */
#define SDL_HAPTIC_DUMMY      1
#define SDL_SENSOR_DUMMY      1

#undef SDL_POWER_WINDOWS
#define SDL_POWER_DISABLED    1

#undef SDL_VIDEO_RENDER_D3D
#undef SDL_VIDEO_RENDER_D3D11
#undef SDL_VIDEO_RENDER_D3D12
#undef SDL_VIDEO_RENDER_OGL
#undef SDL_VIDEO_RENDER_OGL_ES2
#undef SDL_VIDEO_OPENGL
#undef SDL_VIDEO_OPENGL_WGL
#undef SDL_VIDEO_OPENGL_EGL
#undef SDL_VIDEO_OPENGL_ES2
#undef SDL_VIDEO_VULKAN

#endif
