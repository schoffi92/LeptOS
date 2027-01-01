# src/user/mk/glu.mk (included by src/user/Makefile, after gl.mk).
#
# LeptOS's GLU (lib/glu, ours; docs/opengl.md): the GL Utility library's
# matrix helpers, image scaling and mipmaps, quadrics and strings, on top
# of our libGL. No tessellator or NURBS. Its header is Mesa GLU's
# <GL/glu.h>, unmodified (third_party/glheaders/GL/glu.h).
#
#   GLU_LIB  libGLU.a, -fPIC; mk/sharedlibs.mk makes /lib/libGLU.so of it
GLU_DIR  := lib/glu
GLU_SRC  := $(wildcard $(GLU_DIR)/*.c)
GLU_LIB  := $(BUILD_DIR)/app/lib/libGLU.a
GLU_OBJS := $(patsubst $(GLU_DIR)/%.c,$(BUILD_DIR)/app/lib/glu/%.o,$(GLU_SRC))

$(BUILD_DIR)/app/lib/glu/%.o: $(GLU_DIR)/%.c $(THIRD_PARTY)/glheaders/GL/glu.h Makefile mk/glu.mk
	@mkdir -p $(dir $@)
	$(CC) $(APP_CFLAGS) $(GL_CFLAGS) -fPIC -c $< -o $@

$(GLU_LIB): $(GLU_OBJS)
	$(AR) rcs $@.new $^
	mv $@.new $@
