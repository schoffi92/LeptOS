# src/user/mk/gl.mk (included by src/user/Makefile).
#
# LeptOS's OpenGL 1.1 (lib/gl, ours; docs/opengl.md): a software
# rasterizer behind GL's own interface, with <GL/lept.h> for contexts on
# gfx windows. The GL headers are Mesa's, unmodified
# (third_party/glheaders: GL/gl.h, GL/glext.h, KHR/khrplatform.h).
#
#   GL_LIB     libGL.a, -fPIC; mk/sharedlibs.mk makes /lib/libGL.so of it
#   GL_CFLAGS  what a program using GL compiles with: <GL/gl.h> and
#              <GL/lept.h>
GL_DIR    := lib/gl
GL_SRC    := $(wildcard $(GL_DIR)/*.c)
GL_LIB    := $(BUILD_DIR)/app/lib/libGL.a
GL_OBJS   := $(patsubst $(GL_DIR)/%.c,$(BUILD_DIR)/app/lib/gl/%.o,$(GL_SRC))
GL_CFLAGS := -I$(THIRD_PARTY)/glheaders -I$(GL_DIR)

$(BUILD_DIR)/app/lib/gl/%.o: $(GL_DIR)/%.c $(wildcard $(GL_DIR)/*.h $(GL_DIR)/GL/*.h) Makefile mk/gl.mk
	@mkdir -p $(dir $@)
	$(CC) $(APP_CFLAGS) $(GL_CFLAGS) -fPIC -c $< -o $@

$(GL_LIB): $(GL_OBJS)
	$(AR) rcs $@.new $^
	mv $@.new $@
