/* libwemdec.so: makes the launcher's music on the headset, from the player's own game files.
 * Same result as tools\make-launcher-music.ps1 on the PC, for installs made by the launcher's
 * Steam download (no PC involved):
 *   one Wwise stream (RIFF .wem) at a known offset in WillowGame/CookedPCConsole/Audio_Streaming.pck
 *   -> vgmstream (Wwise Vorbis -> 16-bit PCM)
 *   -> gain towards about -16 LUFS (RMS-based estimate, peak kept under -1.5 dBFS)
 *   -> libvorbis encoder (quality 0.5) -> launcher-music.ogg
 * Java: MusicMaker.make(String pck, long offset, String outOgg, String tmpDir) -> 0 ok, <0 error. */
#include <jni.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <android/log.h>
#include <vorbis/vorbisenc.h>
#include "libvgmstream.h"
#include "libvgmstream_streamfile.h"

#define MUSIC_RMS_DB -16.0   /* menu theme: RMS -23.5 dB = -22.3 LUFS, so -16 dB RMS ~ -15 LUFS (the PC file) */
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, "bl2vr-music", __VA_ARGS__)

/* the RIFF chunk at off in the package -> tmp file (vgmstream picks the format by the .wem name) */
static int extract_wem(const char *pck, int64_t off, const char *wem) {
    FILE *in = fopen(pck, "rb");
    if (!in) return -1;
    uint8_t h[8];
    if (fseeko(in, (off_t)off, SEEK_SET) || fread(h, 1, 8, in) != 8 || memcmp(h, "RIFF", 4)) { fclose(in); return -2; }
    uint32_t len = (uint32_t)h[4] | (uint32_t)h[5] << 8 | (uint32_t)h[6] << 16 | (uint32_t)h[7] << 24;
    len += 8;
    if (len < 64 || len > (64u << 20)) { fclose(in); return -3; }
    uint8_t *b = malloc(len);
    if (!b) { fclose(in); return -4; }
    fseeko(in, (off_t)off, SEEK_SET);
    size_t got = fread(b, 1, len, in);
    fclose(in);
    if (got != len) { free(b); return -5; }
    FILE *out = fopen(wem, "wb");
    if (!out) { free(b); return -6; }
    size_t put = fwrite(b, 1, len, out);
    fclose(out); free(b);
    return put == len ? 0 : -7;
}

/* decodes the whole stream to interleaved int16 */
static int16_t *decode(const char *wem, int *channels, int *rate, int64_t *frames) {
    libstreamfile_t *sf = libstreamfile_open_from_stdio(wem);
    if (!sf) return 0;
    libvgmstream_config_t cfg; memset(&cfg, 0, sizeof cfg);
    cfg.ignore_loop = true;                           /* the stream once: the launcher loops it */
    cfg.force_sfmt = LIBVGMSTREAM_SFMT_PCM16;
    libvgmstream_t *v = libvgmstream_create(sf, 0, &cfg);
    libstreamfile_close(sf);
    if (!v) return 0;
    *channels = v->format->channels; *rate = v->format->sample_rate;
    int64_t cap = v->format->play_samples > 0 ? v->format->play_samples : (int64_t)*rate * 600;
    int16_t *pcm = malloc((size_t)cap * (size_t)*channels * sizeof *pcm);
    int64_t n = 0;
    while (pcm && !v->decoder->done) {
        if (libvgmstream_render(v) < 0) break;
        int s = v->decoder->buf_samples;
        if (s <= 0) continue;
        if (n + s > cap) {
            int64_t nc = (n + s) * 2;
            int16_t *p2 = realloc(pcm, (size_t)nc * (size_t)*channels * sizeof *pcm);
            if (!p2) { free(pcm); pcm = 0; break; }
            pcm = p2; cap = nc;
        }
        memcpy(pcm + n * *channels, v->decoder->buf, (size_t)s * (size_t)*channels * sizeof *pcm);
        n += s;
    }
    libvgmstream_free(v);
    *frames = n;
    return pcm;
}

/* soft peak limiter: straight below 0.6, then bends smoothly towards the -1.5 dBFS ceiling
 * (0.84), the same job ffmpeg's loudnorm true-peak limit does on the PC */
static float limit(float x) {
    const float knee = 0.6f, room = 0.84f - 0.6f;
    float a = fabsf(x);
    if (a <= knee) return x;
    float y = knee + room * tanhf((a - knee) / room);
    return x < 0 ? -y : y;
}

static int encode_ogg(const char *path, const int16_t *pcm, int64_t frames, int ch, int rate, float gain) {
    FILE *f = fopen(path, "wb");
    if (!f) return -10;
    vorbis_info vi; vorbis_info_init(&vi);
    if (vorbis_encode_init_vbr(&vi, ch, rate, 0.5f)) { fclose(f); vorbis_info_clear(&vi); return -11; }
    vorbis_comment vc; vorbis_comment_init(&vc); vorbis_comment_add_tag(&vc, "ENCODER", "bl2vr launcher");
    vorbis_dsp_state vd; vorbis_analysis_init(&vd, &vi);
    vorbis_block vb; vorbis_block_init(&vd, &vb);
    ogg_stream_state os; ogg_stream_init(&os, 0x6c32);
    ogg_packet hp, hc, hcode; ogg_page og; ogg_packet op;
    vorbis_analysis_headerout(&vd, &vc, &hp, &hc, &hcode);
    ogg_stream_packetin(&os, &hp); ogg_stream_packetin(&os, &hc); ogg_stream_packetin(&os, &hcode);
    while (ogg_stream_flush(&os, &og)) { fwrite(og.header, 1, (size_t)og.header_len, f); fwrite(og.body, 1, (size_t)og.body_len, f); }
    const int64_t step = 4096;
    for (int64_t at = 0; at <= frames; at += step) {
        int64_t n = frames - at < step ? frames - at : step;
        if (n > 0) {
            float **buf = vorbis_analysis_buffer(&vd, (int)n);
            for (int64_t i = 0; i < n; i++)
                for (int c = 0; c < ch; c++) buf[c][i] = limit(pcm[(at + i) * ch + c] / 32768.f * gain);
        }
        vorbis_analysis_wrote(&vd, (int)(n > 0 ? n : 0));   /* 0 = end of stream */
        while (vorbis_analysis_blockout(&vd, &vb) == 1) {
            vorbis_analysis(&vb, 0); vorbis_bitrate_addblock(&vb);
            while (vorbis_bitrate_flushpacket(&vd, &op)) {
                ogg_stream_packetin(&os, &op);
                while (ogg_stream_pageout(&os, &og)) { fwrite(og.header, 1, (size_t)og.header_len, f); fwrite(og.body, 1, (size_t)og.body_len, f); }
            }
        }
        if (n <= 0) break;
    }
    while (ogg_stream_flush(&os, &og)) { fwrite(og.header, 1, (size_t)og.header_len, f); fwrite(og.body, 1, (size_t)og.body_len, f); }
    ogg_stream_clear(&os); vorbis_block_clear(&vb); vorbis_dsp_clear(&vd); vorbis_comment_clear(&vc); vorbis_info_clear(&vi);
    return fclose(f) ? -12 : 0;
}

JNIEXPORT jint JNICALL Java_com_bl2vrport_borderlands2vr_MusicMaker_make(JNIEnv *env, jclass cls, jstring jpck, jlong off, jstring jout, jstring jtmp) {
    (void)cls;
    const char *pck = (*env)->GetStringUTFChars(env, jpck, 0);
    const char *out = (*env)->GetStringUTFChars(env, jout, 0);
    const char *tmp = (*env)->GetStringUTFChars(env, jtmp, 0);
    char wem[1024], part[1024];
    snprintf(wem, sizeof wem, "%s/menu.wem", tmp);
    snprintf(part, sizeof part, "%s.part", out);
    clock_t t0 = clock();
    int r = extract_wem(pck, (int64_t)off, wem);
    int ch = 0, rate = 0; int64_t frames = 0; int16_t *pcm = 0;
    if (!r) { pcm = decode(wem, &ch, &rate, &frames); if (!pcm || frames <= 0 || ch <= 0) r = -20; }
    remove(wem);
    if (!r) {
        /* loudness: RMS of the whole track (both channels) to MUSIC_RMS_DB, which lands this music
         * near the PC file's level (ffmpeg loudnorm, -15 LUFS measured); limit() keeps the peaks
         * under -1.5 dBFS. Gain capped at 4x (12 dB) for safety. */
        double sum = 0;
        for (int64_t i = 0; i < frames * ch; i++) { double s = pcm[i]; sum += s * s; }
        double rms = sqrt(sum / (double)(frames * ch)) / 32768.0;
        double gain = rms > 0 ? pow(10, MUSIC_RMS_DB / 20) / rms : 1;
        if (gain > 4) gain = 4;
        r = encode_ogg(part, pcm, frames, ch, rate, (float)gain);
        if (!r && rename(part, out)) r = -13;
        if (r) remove(part);
        LOGI("music: %lld frames, %d ch, %d Hz, gain %.2f, %s (%.1f s cpu)", (long long)frames, ch, rate, gain, r ? "FAILED" : out,
             (double)(clock() - t0) / CLOCKS_PER_SEC);
    } else LOGI("music: failed before encoding (%d)", r);
    free(pcm);
    (*env)->ReleaseStringUTFChars(env, jpck, pck);
    (*env)->ReleaseStringUTFChars(env, jout, out);
    (*env)->ReleaseStringUTFChars(env, jtmp, tmp);
    return r;
}
