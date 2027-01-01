# src/packs/ffplay/pack.mk - builds ffplay.lapp (included by the top Makefile).
#
# The Video Player (docs/video.md): FFmpeg's ffplay, unmodified, on
# libSDL2.so and the FFmpeg libraries (src/user/mk/ffmpeg.mk builds it),
# started by videoplay (src/user/apps/videoplay), which picks a file when
# given none and checks it can be played. FFmpeg's licence goes with it,
# and the wrapper's translations (src/packs/ffplay/locale, domain
# "ffplay"; mk/locale.mk).
FFPLAY_LAPP := $(BUILD_DIR)/ffplay.lapp
PACKS += $(FFPLAY_LAPP)
$(FFPLAY_LAPP): $(MKPACK) src/packs/ffplay/manifest.json $(DP)/videoplay $(DP)/ffplay \
                third_party/ffmpeg/LICENSE.md third_party/ffmpeg/COPYING.LGPLv2.1 \
                src/share/Desktop/VideoPlayer.desktop $(call pack_locale_mo,ffplay)
	$(MKPACK) $@ src/packs/ffplay/manifest.json bin/videoplay=$(DP)/videoplay bin/ffplay=$(DP)/ffplay \
	    share/ffplay/LICENSE.md=third_party/ffmpeg/LICENSE.md \
	    share/ffplay/COPYING.LGPLv2.1=third_party/ffmpeg/COPYING.LGPLv2.1 \
	    share/applications/VideoPlayer.desktop=src/share/Desktop/VideoPlayer.desktop \
	    $(call pack_locale,ffplay)
