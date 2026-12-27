/* wma_decode.c - Rockbox's libwma over packets, see wma_decode.h.
 *
 * A demultiplexer reads the container and gives each media object as a packet:
 * it holds one or more WMA superframes of block_align bytes. */

#include "platform.h"        /* rockbox-shim: must come before Rockbox's headers */
#include <stdlib.h>
#include <string.h>
#include "codecs/libasf/asf.h"
#include "wmadec.h"
#include "wma_decode.h"

/* libwma keeps its working buffers in file-scope arrays: one stream at a time */
static int busy;

struct wma_stream {
    asf_waveformatex_t wfx;
    WMADecodeContext *dec;
    const uint8_t *data;      /* the packet, that the caller keeps */
    size_t pos, size;
    const uint8_t *sf;        /* current superframe */
    int sf_len, sf_frames, sf_frame;
};

static uint32_t rd16(const uint8_t *p) { return p[0] | p[1] << 8; }
static uint32_t rd32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }

wma_stream *wma_open(const uint8_t *format, size_t size, int *err) {
    wma_stream *f = NULL;
    size_t extra;
    int e = WMA_ERR_CODEC;
    if (busy) { e = WMA_ERR_BUSY; goto fail; }
    if (size < 18) goto fail;
    f = calloc(1, sizeof(*f));
    if (!f) { e = WMA_ERR_MEMORY; goto fail; }
    f->wfx.codec_id = rd16(format);
    f->wfx.channels = rd16(format + 2);
    f->wfx.rate = rd32(format + 4);
    f->wfx.bitrate = rd32(format + 8) * 8;
    f->wfx.blockalign = rd16(format + 12);
    f->wfx.bitspersample = rd16(format + 14);
    extra = rd16(format + 16);
    if (extra > size - 18) extra = size - 18;
    if (extra > sizeof(f->wfx.data)) extra = sizeof(f->wfx.data);
    f->wfx.datalen = extra;
    memcpy(f->wfx.data, format + 18, extra);
    if (f->wfx.codec_id != ASF_CODEC_ID_WMAV1 && f->wfx.codec_id != ASF_CODEC_ID_WMAV2) goto fail;
    if (f->wfx.channels < 1 || f->wfx.channels > MAX_CHANNELS || !f->wfx.rate) goto fail;

    f->dec = calloc(1, sizeof(*f->dec));
    if (!f->dec) { e = WMA_ERR_MEMORY; goto fail; }
    if (wma_decode_init(f->dec, &f->wfx) < 0) goto fail;
    busy = 1;
    return f;
fail:
    if (f) { free(f->dec); free(f); }
    if (err) *err = e;
    return NULL;
}

int wma_channels(const wma_stream *f) { return f->wfx.channels; }
int wma_sample_rate(const wma_stream *f) { return f->wfx.rate; }
int wma_frame_samples(const wma_stream *f) { return f->dec->frame_len; }
int wma_max_samples(void) { return BLOCK_MAX_SIZE; }

void wma_packet(wma_stream *f, const uint8_t *data, size_t size) {
    f->data = data;
    f->size = size;
    f->pos = 0;
    f->sf_frame = f->sf_frames = 0;
}

/* libwma's output is fixed point with 29 fractional bits, brought to 16 bits
 * with an arithmetic shift and a clip, as Rockbox's DSP does. It is also
 * inverted: measured against the signal an encoder was given, every sample
 * comes out negated (ffmpeg's decoder keeps the sign), so it is negated back. */
static int16_t to_s16(fixed32 v) {
    int64_t s = (-(int64_t)v) >> 14;
    return s > 32767 ? 32767 : s < -32768 ? -32768 : (int16_t)s;
}

int wma_decode(wma_stream *f, int16_t *pcm) {
    for (;;) {
        if (f->sf_frame < f->sf_frames) {
            int n = wma_decode_superframe_frame(f->dec, f->sf, f->sf_len);
            f->sf_frame++;
            if (n < 0) {
                /* drop the rest of this superframe, as Rockbox does */
                f->sf_frame = f->sf_frames;
                f->dec->last_superframe_len = 0;
                f->dec->last_bitoffset = 0;
                return WMA_ERR_DECODE;
            }
            if (n > 0) {
                int ch = f->wfx.channels;
                for (int c = 0; c < ch; c++)
                    for (int i = 0; i < n; i++)
                        pcm[i * ch + c] = to_s16((*f->dec->frame_out)[c][i]);
                return n;
            }
            continue;
        }
        if (f->pos < f->size) {
            /* one media object may carry several superframes of block_align bytes */
            size_t left = f->size - f->pos;
            int len = (f->wfx.blockalign && left % f->wfx.blockalign == 0) ? f->wfx.blockalign : (int)left;
            f->sf = f->data + f->pos;
            f->sf_len = len;
            f->pos += len;
            wma_decode_superframe_init(f->dec, f->sf, len);
            f->sf_frames = f->dec->nb_frames;
            f->sf_frame = 0;
            continue;
        }
        return 0;
    }
}

int wma_flush(wma_stream *f, int16_t *pcm) {
    int ch = f->wfx.channels, n = f->dec->frame_len;
    for (int c = 0; c < ch; c++)
        for (int i = 0; i < n; i++)
            pcm[i * ch + c] = to_s16((*f->dec->frame_out)[c][n + i]);
    return n;
}

void wma_close(wma_stream *f) {
    if (!f) return;
    free(f->dec);
    free(f);
    busy = 0;
}
