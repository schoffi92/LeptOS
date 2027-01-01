/*
 * videoplay - the Video Player's entry (ffplay.lapp, src/packs/ffplay;
 * docs/video.md): picks a file if it is given none, checks that it can be
 * played, then plays it with FFmpeg's ffplay.
 *
 *   videoplay <ffplay> [file]
 *
 * <ffplay> is the player's path: the manifest passes ${pack}/bin/ffplay.
 * With no file, the open dialog (filedlg) lists the kinds of file the pack
 * opens (its file_types).
 *
 * ffplay itself is unmodified (third_party/ffmpeg/fftools/ffplay.c): its
 * window, its keys (space pauses, the arrows seek, f is full screen, q or
 * Escape quits) and its messages are upstream's. It exits 0 even when it
 * cannot open the file, so the check is made here first, with
 * libavformat: the file is opened, its streams found, and at least one
 * picture or sound stream must have a decoder. If not, a message box says
 * why (in the user's language, domain "ffplay"; FFmpeg's own reason in
 * English below it).
 *
 * Exit status: ffplay's; 0 when the dialog is cancelled, 1 when the file
 * cannot be played, 2 for a wrong command line.
 */
#include <spawn.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>

#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/log.h>

#include "gfx.h"
#include "libintl.h"

#define _(s) gettext(s)

extern char **environ;

/* What the open dialog lists: the manifest's file_types, then anything. */
static const char FILTER[] = ".mkv,.webm,.mp4,.m4v,.mov,.avi,.mpg,.mpeg,.ts,.ogv,.flv,.wmv,.3gp,*";

/* NULL if the file can be played; else why not, with FFmpeg's details (or
 * the codec it has no decoder for) in `detail`. */
static const char *check(const char *path, char *detail, size_t n)
{
    AVFormatContext *fmt = NULL;
    int err = avformat_open_input(&fmt, path, NULL, NULL);
    if (err < 0) {
        av_strerror(err, detail, n);
        return _("The player does not know this kind of file, or it cannot be read.");
    }
    err = avformat_find_stream_info(fmt, NULL);
    if (err < 0) {
        av_strerror(err, detail, n);
        avformat_close_input(&fmt);
        return _("The player cannot find pictures or sound in this file.");
    }
    int playable = 0;
    for (unsigned i = 0; i < fmt->nb_streams; i++) {
        const AVCodecParameters *par = fmt->streams[i]->codecpar;
        if (par->codec_type != AVMEDIA_TYPE_VIDEO && par->codec_type != AVMEDIA_TYPE_AUDIO)
            continue;
        if (avcodec_find_decoder(par->codec_id))
            playable = 1;
        else
            snprintf(detail, n, "%s", avcodec_get_name(par->codec_id));
    }
    avformat_close_input(&fmt);
    if (!playable)
        return detail[0] ? _("The player has no decoder for the pictures or sound in this file.")
                         : _("The player cannot find pictures or sound in this file.");
    return NULL;
}

int main(int argc, char **argv)
{
    bindtextdomain("ffplay", "/apps/ffplay/locale");
    textdomain("ffplay");
    if (argc < 2 || argc > 3) {
        fprintf(stderr, "usage: videoplay <ffplay> [file]\n");
        return 2;
    }

    char chosen[1024];
    const char *file = argv[2];
    if (!file) {
        if (gfx_open_file(FILTER, NULL, chosen, sizeof chosen) != 0)
            return 0;
        file = chosen;
    }

    av_log_set_level(AV_LOG_QUIET);
    char detail[256] = "";
    const char *why = check(file, detail, sizeof detail);
    if (why) {
        char msg[1600];
        snprintf(msg, sizeof msg, "%s\n\n%s%s%s", file, why, detail[0] ? "\n" : "", detail);
        gfx_message("error", "ok", msg);
        return 1;
    }

    /* -i: a file name starting with '-' is still a file. */
    char *args[] = { argv[1], "-hide_banner", "-nostats", "-i", (char *)file, NULL };
    pid_t pid;
    int err = posix_spawn(&pid, argv[1], NULL, NULL, args, environ);
    if (err) {
        char msg[1600];
        snprintf(msg, sizeof msg, "%s\n\n%s\n%s", argv[1], _("The player could not be started."), strerror(err));
        gfx_message("error", "ok", msg);
        return 1;
    }
    int status;
    if (waitpid(pid, &status, 0) < 0)
        return 1;
    return WIFEXITED(status) ? WEXITSTATUS(status) : 1;
}
