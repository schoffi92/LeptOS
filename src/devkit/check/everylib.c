/*
 * everylib.c - one function of every library in the devkit, each from its
 * own header: linked with leptos-cc, the program needs every library
 * (they are linked "as needed"), so each header and its .so agree. Never
 * run: tools/devkit-check.sh only links it and reads what it needs.
 */
#include <stdio.h>
#include <gfx.h>
#include <image.h>
#include <audiodec.h>
#include <libintl.h>
#include <mgf.h>
#include <lgame.h>
#include <ldaemon.h>
#include <lsound.h>
#include <lept/tls.h>
#include <lept/httpc.h>
#include <lept/uitheme.h>
#include <lept/padcfg.h>
#include <lept/utf8.h>
#include <lept/xml.h>
#include <openssl/ssl.h>
#include <curl/curl.h>
#include <zlib.h>
#include <png.h>
#include <jpeglib.h>
#include <cJSON.h>
#include <expat.h>
#include <textlayout.h>
#include <pdfout.h>
#include <doc.h>
#include <officefile.h>
#include <sheet.h>
#include <mail.h>
#include <pim.h>
#include <print.h>
#include <lua.h>
#include <lauxlib.h>
#include <ft2build.h>
#include FT_FREETYPE_H
#include <ogg/ogg.h>
#include <vorbis/codec.h>
#include <vorbis/vorbisfile.h>
#include <vorbis/vorbisenc.h>
#include <sharpyuv/sharpyuv.h>
#include <webp/decode.h>
#include <webp/demux.h>
#include <webp/mux.h>
#include <libtcc.h>
#include <ffi.h>
#include <monocypher.h>
#include <SDL.h>
#include <GL/gl.h>
#include <GL/glu.h>
#include <dav1d/dav1d.h>
#include <libavutil/avutil.h>
#include <libswresample/swresample.h>
#include <libswscale/swscale.h>
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavfilter/avfilter.h>
#include <libavdevice/avdevice.h>

typedef void (*fn)(void);
#define F(f) (fn)(f)

/* volatile: kept, and the linker must find every one */
volatile fn every[] = {
    F(printf),                                       /* libc */
    F(gfx_open), F(ui_theme_load), F(padcfg_load), F(xml_parse),   /* libgfx */
    F(mgf_init),                                     /* libmgf */
    F(lgame_init),                                   /* libgame */
    F(ldaemon_run),                                  /* libdaemon */
    F(lsound_open),                                  /* libsound */
    F(image_load), F(l2d_canvas_new), F(tl_layout), F(pdf_create), F(doc_open), F(of_zip_open), F(sh_new), F(mail_parse), F(pim_parse),
    F(print_find), F(audiodec_open), F(textdomain),
    F(tls_connect), F(http_fetch), F(SSL_new),       /* libtls */
    F(curl_easy_init), F(zlibVersion), F(png_get_libpng_ver), F(jpeg_std_error),
    F(cJSON_Version), F(XML_ExpatVersion), F(luaL_newstate), F(FT_Init_FreeType),
    F(ogg_sync_init), F(vorbis_info_init), F(ov_clear), F(vorbis_encode_init_vbr),
    F(SharpYuvGetVersion), F(WebPGetDecoderVersion), F(WebPGetDemuxVersion), F(WebPGetMuxVersion),
    F(tcc_new), F(ffi_prep_cif), F(crypto_blake2b), F(SDL_Init), F(glClear), F(gluPerspective),
    F(dav1d_version), F(av_version_info), F(swresample_version), F(swscale_version),
    F(avcodec_version), F(avformat_version), F(avfilter_version), F(avdevice_version),
};

int main(void)
{
    char buf[UTF8_MAX];
    return utf8_encode(0x263A, buf) == 3 ? 0 : 1;      /* header only: inline */
}
