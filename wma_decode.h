/* wma_decode.h - Windows Media Audio v1/v2, decoded by Rockbox's fixed-point
 * libwma.
 *
 * This side sees only Rockbox's headers and exposes a C API with no borrowed
 * types; dec_wma.c sees only GPAC's. It also builds natively, for checking
 * the decoding against another decoder. */
#ifndef WMA_DECODE_H
#define WMA_DECODE_H

#include <stddef.h>
#include <stdint.h>

typedef struct wma_stream wma_stream;

/* error codes */
#define WMA_ERR_CODEC       -1  /* not WMA v1 or v2, or not described */
#define WMA_ERR_MEMORY      -2
#define WMA_ERR_DECODE      -3
#define WMA_ERR_BUSY        -4  /* another stream is open: libwma keeps its state in globals */

/* format: the WAVEFORMATEX of the stream and what follows it. Returns NULL and
 * sets *err on failure. */
wma_stream *wma_open(const uint8_t *format, size_t size, int *err);

int wma_channels(const wma_stream *f);
int wma_sample_rate(const wma_stream *f);
int wma_frame_samples(const wma_stream *f);
int wma_max_samples(void);                     /* most samples per channel one wma_decode returns */

/* The packet to decode next: data must stay valid until it is all decoded. */
void wma_packet(wma_stream *f, const uint8_t *data, size_t size);

/* Decodes the next frame into pcm (interleaved signed 16-bit, room for
 * wma_max_samples() * channels). Returns the number of samples per channel,
 * 0 at the end of the packet, or a WMA_ERR_ code. */
int wma_decode(wma_stream *f, int16_t *pcm);

/* What is left once all the packets are decoded: the end of the last frame.
 * Same pcm and result as wma_decode. */
int wma_flush(wma_stream *f, int16_t *pcm);

void wma_close(wma_stream *f);

#endif
