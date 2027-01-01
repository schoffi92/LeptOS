#!/bin/sh
# tools/make-media.sh - the test clips fftest decodes on LeptOS (make
# media-samples, mk/media.mk; docs/video.md).
#
#   sh tools/make-media.sh <reference ffmpeg> <out dir>
#
# The clips are encoded by the build machine's own ffmpeg (Ubuntu's: it has
# the x264, x265, libvpx, libaom, Opus, Vorbis, Theora and LAME encoders; a
# development requirement only), from FFmpeg's test sources: two seconds of
# testsrc2 at 320x240, 25 frames a second, with a tone. They are never
# committed. Each one's reference output, <clip>.framemd5 (an MD5 of every
# decoded frame and audio packet), comes from <reference ffmpeg>: our own
# FFmpeg source, built for the build machine (tools/build-ffmpeg.sh with
# FF_HOST=1), so LeptOS must give exactly the same. `list` names the clips.
set -e

REF=$1
OUT=$2
command -v ffmpeg > /dev/null || {
    echo "make-media.sh: needs the build machine's ffmpeg, to encode the clips:" >&2
    echo "    sudo apt install ffmpeg" >&2
    exit 1
}
mkdir -p "$OUT"
cd "$OUT"

V="-f lavfi -i testsrc2=size=320x240:rate=25:duration=2"
A="-f lavfi -i sine=frequency=440:sample_rate=44100:duration=2"
ENC="ffmpeg -hide_banner -loglevel error -nostdin -y"

# name                  video                                              audio
clip() {
    name=$1; shift
    # shellcheck disable=SC2086
    $ENC $V $A -map 0:v -map 1:a "$@" -ac 2 "$name"
}
clip h264_aac.mp4       -c:v libx264 -preset veryfast -pix_fmt yuv420p      -c:a aac -b:a 96k
clip h264_ac3.ts        -c:v libx264 -preset veryfast -pix_fmt yuv420p      -c:a ac3
clip hevc_opus.mkv      -c:v libx265 -preset ultrafast -pix_fmt yuv420p -x265-params log-level=error -c:a libopus
clip vp9_opus.webm      -c:v libvpx-vp9 -deadline realtime -cpu-used 8 -b:v 300k -c:a libopus
clip vp8_vorbis.webm    -c:v libvpx -deadline realtime -cpu-used 8 -b:v 300k -c:a libvorbis
clip mpeg4_mp3.avi      -c:v mpeg4 -q:v 4                                    -c:a libmp3lame
clip divx3_mp3.avi      -c:v msmpeg4 -q:v 4                                  -c:a libmp3lame
clip wmv2_wmav2.wmv     -c:v wmv2 -q:v 4                                     -c:a wmav2
clip mpeg2_mp2.mpg      -c:v mpeg2video -q:v 4                               -c:a mp2
clip flv1_mp3.flv       -c:v flv -q:v 4                                      -c:a libmp3lame
clip theora_vorbis.ogv  -c:v libtheora -q:v 6                                -c:a libvorbis
clip mjpeg_pcm.avi      -c:v mjpeg -q:v 4                                    -c:a pcm_s16le
clip eac3_alac.mkv      -c:v mpeg4 -q:v 4                                    -c:a eac3
$ENC $A -c:a alac alac.m4a
# AV1 (libaom, fastest setting; ffmpeg 4.2 calls it experimental), decoded
# on LeptOS by dav1d: 8-bit and 10-bit, in WebM and MP4, and a bare AV1
# stream (IVF, no sound).
AOM="-c:v libaom-av1 -strict experimental -cpu-used 8 -row-mt 1 -b:v 200k"
clip av1_opus.webm      $AOM -pix_fmt yuv420p                                -c:a libopus
clip av1_10bit_aac.mp4  $AOM -pix_fmt yuv420p10le                            -c:a aac -b:a 96k
# shellcheck disable=SC2086
$ENC $V $AOM -pix_fmt yuv420p av1.ivf
# Two bigger ones, for the player's speed (fftest plays them and logs the
# frames it dropped): five seconds of 720p H.264 and of 1080p HEVC.
big() {
    name=$1; size=$2; shift 2
    $ENC -f lavfi -i "testsrc2=size=$size:rate=25:duration=5" \
         -f lavfi -i sine=frequency=440:sample_rate=44100:duration=5 \
         -map 0:v -map 1:a "$@" -ac 2 "$name"
}
big h264_720p_aac.mp4   1280x720  -c:v libx264 -preset veryfast -crf 26 -pix_fmt yuv420p -c:a aac -b:a 96k
big hevc_1080p_opus.mkv 1920x1080 -c:v libx265 -preset ultrafast -crf 28 -pix_fmt yuv420p \
    -x265-params log-level=error -c:a libopus

ls *.* | grep -v '\.framemd5$' > list

# The references, made as fftest makes LeptOS's: every stream, bit-exact
# (no version numbers in the output).
for c in $(cat list); do
    "$REF" -hide_banner -loglevel error -nostdin -y -i "$c" -map 0 \
        -flags +bitexact -fflags +bitexact -f framemd5 "$c.framemd5"
done
echo "make-media.sh: $(wc -l < list) clips, $(du -ch $(cat list) | tail -1 | cut -f1), in $OUT"
