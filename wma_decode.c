/* wma_decode.c - ASF reading and Rockbox libwma decoding, see wma_decode.h.
 *
 * Rockbox reads ASF with its own playback API (codecs/libasf, which also
 * does not reassemble a media object split across packets); this reader
 * works on the file in memory instead, after the ASF specification:
 * header objects, then data packets, whose payloads are put back together
 * into media objects. Each media object holds one or more WMA superframes
 * of block_align bytes. */

#include "platform.h"        /* rockbox-shim: must come before Rockbox's headers */
#include <stdlib.h>
#include <string.h>
#include "codecs/libasf/asf.h"
#include "wmadec.h"
#include "wma_decode.h"

/* libwma keeps its working buffers in file-scope arrays: one file at a time */
static int busy;

struct wma_file {
    asf_waveformatex_t wfx;
    WMADecodeContext *dec;
    uint64_t duration_ms;
    uint8_t *objs;            /* media objects of the audio stream, end to end */
    size_t objs_len;
    size_t *obj_ends;         /* end offset of each object in objs */
    size_t nobj, obj;         /* object count, next object */
    const uint8_t *sf;        /* current superframe */
    int sf_len, sf_frames, sf_frame;
    size_t sf_pos, sf_end;    /* superframes left in the current object */
};

static const uint8_t guid_header[16]   = { 0x30,0x26,0xB2,0x75,0x8E,0x66,0xCF,0x11,0xA6,0xD9,0x00,0xAA,0x00,0x62,0xCE,0x6C };
static const uint8_t guid_data[16]     = { 0x36,0x26,0xB2,0x75,0x8E,0x66,0xCF,0x11,0xA6,0xD9,0x00,0xAA,0x00,0x62,0xCE,0x6C };
static const uint8_t guid_file[16]     = { 0xA1,0xDC,0xAB,0x8C,0x47,0xA9,0xCF,0x11,0x8E,0xE4,0x00,0xC0,0x0C,0x20,0x53,0x65 };
static const uint8_t guid_stream[16]   = { 0x91,0x07,0xDC,0xB7,0xB7,0xA9,0xCF,0x11,0x8E,0xE6,0x00,0xC0,0x0C,0x20,0x53,0x65 };
static const uint8_t guid_audio[16]    = { 0x40,0x9E,0x69,0xF8,0x4D,0x5B,0xCF,0x11,0xA8,0xFD,0x00,0x80,0x5F,0x5C,0x44,0x2B };
static const uint8_t guid_hdr_ext[16]  = { 0xB5,0x03,0xBF,0x5F,0x2E,0xA9,0xCF,0x11,0x8E,0xE3,0x00,0xC0,0x0C,0x20,0x53,0x65 };
static const uint8_t guid_ext_stream[16] = { 0xCB,0xA5,0xE6,0x14,0x72,0xC6,0x32,0x43,0x83,0x99,0xA9,0x69,0x52,0x06,0x5B,0x5A };

static uint32_t rd16(const uint8_t *p) { return p[0] | p[1] << 8; }
static uint32_t rd32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static uint64_t rd64(const uint8_t *p) { return rd32(p) | (uint64_t)rd32(p + 4) << 32; }

/* the 2-bit length types of the packet and payload headers: 0, 1, 2 or 4 bytes */
static int lensz(int t) { return t == 3 ? 4 : t; }
static uint32_t rdvar(const uint8_t *p, int t) { return t == 1 ? p[0] : t == 2 ? rd16(p) : t == 3 ? rd32(p) : 0; }

/* a Stream Properties object (payload after its 24-byte header) */
static void read_stream(wma_file *f, const uint8_t *p, uint64_t len) {
    if (len < 54 + 18 || memcmp(p, guid_audio, 16) || f->wfx.audiostream >= 0) return;
    uint32_t tlen = rd32(p + 40);
    int number = rd16(p + 48) & 0x7F;
    const uint8_t *w = p + 54;
    if (tlen < 18 || 54 + (uint64_t)tlen > len) return;
    f->wfx.audiostream = number;
    f->wfx.codec_id = rd16(w);
    f->wfx.channels = rd16(w + 2);
    f->wfx.rate = rd32(w + 4);
    f->wfx.bitrate = rd32(w + 8) * 8;
    f->wfx.blockalign = rd16(w + 12);
    f->wfx.bitspersample = rd16(w + 14);
    int extra = rd16(w + 16);
    if (extra > (int)tlen - 18) extra = tlen - 18;
    if (extra > (int)sizeof(f->wfx.data)) extra = sizeof(f->wfx.data);
    f->wfx.datalen = extra;
    memcpy(f->wfx.data, w + 18, extra);
}

static int read_header(wma_file *f, const uint8_t *h, uint64_t hsize) {
    uint64_t preroll = 0, duration = 0;
    for (uint64_t o = 30; o + 24 <= hsize;) {
        const uint8_t *obj = h + o;
        uint64_t len = rd64(obj + 16);
        if (len < 24 || o + len > hsize) return WMA_ERR_TRUNCATED;
        if (!memcmp(obj, guid_file, 16) && len >= 104) {
            duration = rd64(obj + 64) / 10000;
            preroll = rd64(obj + 80);
            f->wfx.packet_size = rd32(obj + 92);
            f->wfx.numpackets = rd64(obj + 56);
        } else if (!memcmp(obj, guid_stream, 16)) {
            read_stream(f, obj + 24, len - 24);
        } else if (!memcmp(obj, guid_hdr_ext, 16) && len >= 46) {
            /* streams declared only in the header extension: an Extended
             * Stream Properties object may end with a Stream Properties one */
            for (uint64_t e = 46; e + 24 <= len;) {
                const uint8_t *x = obj + e;
                uint64_t xl = rd64(x + 16);
                if (xl < 24 || e + xl > len) break;
                if (!memcmp(x, guid_ext_stream, 16) && xl >= 88) {
                    int names = rd16(x + 84), systems = rd16(x + 86);
                    uint64_t q = 88;
                    for (int i = 0; i < names && q + 4 <= xl; i++) q += 4 + rd16(x + q + 2);
                    for (int i = 0; i < systems && q + 22 <= xl; i++) q += 22 + rd32(x + q + 18);
                    if (q + 24 <= xl && !memcmp(x + q, guid_stream, 16)) {
                        uint64_t sl = rd64(x + q + 16);
                        if (sl >= 24 && q + sl <= xl) read_stream(f, x + q + 24, sl - 24);
                    }
                }
                e += xl;
            }
        }
        o += len;
    }
    f->duration_ms = duration > preroll ? duration - preroll : 0;
    return 0;
}

/* Puts the audio stream's payloads back together into media objects. */
static int read_packets(wma_file *f, const uint8_t *d, uint64_t dlen) {
    uint32_t ps = f->wfx.packet_size;
    size_t cap = 0, ncap = 0;
    int cur_num = -1;
    size_t cur_start = 0, cur_size = 0, cur_got = 0;

    if (ps < 8) return WMA_ERR_TRUNCATED;
    for (uint64_t po = 0; po + ps <= dlen; po += ps) {
        const uint8_t *p = d + po, *end = p + ps;
        const uint8_t *q = p;
        if (*q & 0x80) q += 1 + (*q & 0x0F);         /* error correction data */
        if (q + 2 > end) continue;
        int lf = *q++, pf = *q++;
        int need = lensz((lf >> 5) & 3) + lensz((lf >> 1) & 3) + lensz((lf >> 3) & 3) + 6;
        if (q + need > end) continue;
        uint32_t plen = rdvar(q, (lf >> 5) & 3); q += lensz((lf >> 5) & 3);
        q += lensz((lf >> 1) & 3);                    /* sequence */
        uint32_t pad = rdvar(q, (lf >> 3) & 3); q += lensz((lf >> 3) & 3);
        q += 6;                                       /* send time, duration */
        if (!((lf >> 5) & 3) || plen > ps) plen = ps;
        const uint8_t *pend = p + plen;
        int count = 1, plt = 0, multiple = lf & 1;
        if (multiple) {
            if (q >= pend) continue;
            count = *q & 0x3F;
            plt = *q++ >> 6;
        }
        for (int i = 0; i < count; i++) {
            int rt = pf & 3, ot = (pf >> 2) & 3, nt = (pf >> 4) & 3;
            if (q + 1 + lensz(nt) + lensz(ot) + lensz(rt) > pend) break;
            int stream = *q++ & 0x7F;
            uint32_t num = rdvar(q, nt); q += lensz(nt);
            uint32_t off = rdvar(q, ot); q += lensz(ot);
            uint32_t rlen = rdvar(q, rt); q += lensz(rt);
            if (q + rlen > pend) break;
            const uint8_t *rep = q;
            q += rlen;
            uint32_t len;
            if (multiple) {
                if (q + lensz(plt) > pend) break;
                len = rdvar(q, plt);
                q += lensz(plt);
            } else {
                len = (uint32_t)(pend - q) > pad ? (uint32_t)(pend - q) - pad : 0;
            }
            if (q + len > pend) break;
            const uint8_t *pl = q;
            q += len;
            if (stream != f->wfx.audiostream) continue;

            /* a list of whole objects, each behind its one-byte size
             * ("compressed" payload) or a piece of one object */
            const uint8_t *sub = pl, *subend = pl + len;
            int compressed = rlen == 1;
            if (compressed) sub++;                    /* presentation time delta */
            while (sub < subend) {
                uint32_t n, total, at;
                if (compressed) {
                    n = *sub++;
                    if (sub + n > subend) break;
                    total = n; at = 0;
                    cur_num = -1;
                } else {
                    n = len; total = rlen >= 4 ? rd32(rep) : len; at = off;
                }
                if (at == 0) {
                    cur_num = num; cur_start = f->objs_len; cur_size = total; cur_got = 0;
                } else if ((int)num != cur_num || at != cur_got) {
                    sub += n;                         /* a lost piece: drop the object */
                    cur_num = -1;
                    if (!compressed) break;
                    continue;
                }
                if (cur_got + n > cur_size) n = cur_size - cur_got;
                if (f->objs_len + n > cap) {
                    cap = (f->objs_len + n) * 2 + 65536;
                    uint8_t *nb = realloc(f->objs, cap);
                    if (!nb) return WMA_ERR_MEMORY;
                    f->objs = nb;
                }
                memcpy(f->objs + f->objs_len, sub, n);
                f->objs_len += n;
                cur_got += n;
                sub += compressed ? n : len;
                if (cur_got == cur_size) {
                    if (f->nobj == ncap) {
                        ncap = ncap * 2 + 256;
                        size_t *ne = realloc(f->obj_ends, ncap * sizeof(*ne));
                        if (!ne) return WMA_ERR_MEMORY;
                        f->obj_ends = ne;
                    }
                    f->obj_ends[f->nobj++] = f->objs_len;
                    cur_num = -1;
                } else if (compressed) {
                    f->objs_len = cur_start;
                }
                if (!compressed) break;
            }
        }
    }
    return 0;
}

wma_file *wma_open(const uint8_t *data, size_t size, int *err) {
    int e = 0;
    wma_file *f = NULL;
    if (busy) { e = WMA_ERR_BUSY; goto fail; }
    if (size < 30 || memcmp(data, guid_header, 16)) { e = WMA_ERR_NOT_ASF; goto fail; }
    uint64_t hsize = rd64(data + 16);
    if (hsize > size) { e = WMA_ERR_TRUNCATED; goto fail; }
    f = calloc(1, sizeof(*f));
    if (!f) { e = WMA_ERR_MEMORY; goto fail; }
    f->wfx.audiostream = -1;
    if ((e = read_header(f, data, hsize)) < 0) goto fail;
    if (f->wfx.audiostream < 0) { e = WMA_ERR_NO_AUDIO; goto fail; }
    if (f->wfx.codec_id != ASF_CODEC_ID_WMAV1 && f->wfx.codec_id != ASF_CODEC_ID_WMAV2) { e = WMA_ERR_CODEC; goto fail; }
    if (f->wfx.channels < 1 || f->wfx.channels > MAX_CHANNELS) { e = WMA_ERR_CODEC; goto fail; }

    uint64_t o = hsize;
    if (o + 50 > size || memcmp(data + o, guid_data, 16)) { e = WMA_ERR_TRUNCATED; goto fail; }
    uint64_t dsize = rd64(data + o + 16);
    if (dsize < 50 || o + dsize > size) dsize = size - o;
    if ((e = read_packets(f, data + o + 50, dsize - 50)) < 0) goto fail;

    f->dec = calloc(1, sizeof(*f->dec));
    if (!f->dec) { e = WMA_ERR_MEMORY; goto fail; }
    if (wma_decode_init(f->dec, &f->wfx) < 0) { e = WMA_ERR_CODEC; goto fail; }
    busy = 1;
    return f;
fail:
    if (f) { free(f->dec); free(f->objs); free(f->obj_ends); free(f); }
    if (err) *err = e;
    return NULL;
}

int wma_channels(const wma_file *f) { return f->wfx.channels; }
int wma_sample_rate(const wma_file *f) { return f->wfx.rate; }
int wma_bit_rate(const wma_file *f) { return f->wfx.bitrate; }
int wma_version(const wma_file *f) { return f->wfx.codec_id == ASF_CODEC_ID_WMAV1 ? 1 : 2; }
uint64_t wma_duration_ms(const wma_file *f) { return f->duration_ms; }
int wma_max_samples(void) { return BLOCK_MAX_SIZE; }

/* libwma's output is fixed point with 29 fractional bits, brought to 16 bits
 * with an arithmetic shift and a clip, as Rockbox's DSP does. It is also
 * inverted: measured against the signal an encoder was given, every sample
 * comes out negated (ffmpeg's decoder keeps the sign), so it is negated back. */
static int16_t to_s16(fixed32 v) {
    int64_t s = (-(int64_t)v) >> 14;
    return s > 32767 ? 32767 : s < -32768 ? -32768 : (int16_t)s;
}

int wma_decode(wma_file *f, int16_t *pcm) {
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
        if (f->sf_pos < f->sf_end) {
            /* one media object may carry several superframes of block_align bytes */
            size_t left = f->sf_end - f->sf_pos;
            int len = (f->wfx.blockalign && left % f->wfx.blockalign == 0) ? f->wfx.blockalign : (int)left;
            f->sf = f->objs + f->sf_pos;
            f->sf_len = len;
            f->sf_pos += len;
            wma_decode_superframe_init(f->dec, f->sf, len);
            f->sf_frames = f->dec->nb_frames;
            f->sf_frame = 0;
            continue;
        }
        if (f->obj >= f->nobj) return 0;
        f->sf_pos = f->obj ? f->obj_ends[f->obj - 1] : 0;
        f->sf_end = f->obj_ends[f->obj];
        f->obj++;
    }
}

void wma_close(wma_file *f) {
    if (!f) return;
    free(f->dec);
    free(f->objs);
    free(f->obj_ends);
    free(f);
    busy = 0;
}
