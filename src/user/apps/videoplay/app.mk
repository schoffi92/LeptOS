# src/user/apps/videoplay/app.mk - this app's own build settings (included
# by src/user/Makefile).
#
# The Video Player's entry (ffplay.lapp): FFmpeg's headers, from its source
# and its build dir (the generated avconfig.h and ffversion.h), so the
# FFmpeg build comes first. It links libavformat.so and libavcodec.so.
$(BUILD_DIR)/app/apps/videoplay/%.o: APP_CFLAGS += -I$(FF_SRC) -I$(FF_OUT)
$(BUILD_DIR)/app/apps/videoplay/videoplay.o: $(FF_STAMP)
