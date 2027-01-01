# src/user/apps/glinfo/app.mk - this app's own build settings (included
# by src/user/Makefile, after the libraries).
#
# glinfo, everything about our OpenGL: libGL.so and libGLU.so, with
# <GL/gl.h>, <GL/glu.h> and <GL/lept.h>.
$(BUILD_DIR)/app/apps/glinfo/%.o: APP_CFLAGS += $(GL_CFLAGS)
