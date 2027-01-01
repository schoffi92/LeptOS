# src/user/apps/gears/app.mk - this app's own build settings (included
# by src/user/Makefile, after the libraries).
#
# The OpenGL demo (gears.lapp): libSDL2.so for the window and libGL.so for
# the drawing, with SDL's headers as mk/sdl2.mk stages them and <GL/gl.h>.
APP_LIBS_gears := $(SDL_LIB)
$(BUILD_DIR)/app/apps/gears/%.o: APP_CFLAGS += $(SDL_CFLAGS) $(GL_CFLAGS)
$(BUILD_DIR)/app/apps/gears/gears.o: $(SDL_STAMP)
