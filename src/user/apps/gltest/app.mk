# src/user/apps/gltest/app.mk - this app's own build settings (included
# by src/user/Makefile, after the libraries).
#
# The OpenGL boot test: libGL.so and libGLU.so, with <GL/gl.h>,
# <GL/glu.h> and <GL/lept.h>.
$(BUILD_DIR)/app/apps/gltest/%.o: APP_CFLAGS += $(GL_CFLAGS)
