/* wma_decode.h - Windows Media Audio v1/v2 in ASF, decoded by Rockbox's
 * fixed-point libwma.
 *
 * This side sees only Rockbox's headers and exposes a C API with no borrowed
 * types; dec_wma.c sees only GPAC's. It also builds natively, for checking
 * the decoding against another decoder. */
#ifndef WMA_DECODE_H
#define WMA_DECODE_H

#include <stddef.h>
#include <stdint.h>

typedef struct wma_file wma_file;

/* error codes */
#define WMA_ERR_NOT_ASF     -1  /* no ASF header object */
#define WMA_ERR_NO_AUDIO    -2  /* no audio stream */
#define WMA_ERR_CODEC       -3  /* audio, but not WMA v1 or v2 */
#define WMA_ERR_TRUNCATED   -4  /* header or data object cut short */
#define WMA_ERR_MEMORY      -5
#define WMA_ERR_DECODE      -6
#define WMA_ERR_BUSY        -7  /* another file is open: libwma keeps its state in globals */

/* Parses the header of a whole ASF file held in memory (data must stay valid
 * until wma_close). Returns NULL and sets *err on failure. */
wma_file *wma_open(const uint8_t *data, size_t size, int *err);

int wma_channels(const wma_file *f);
int wma_sample_rate(const wma_file *f);
int wma_bit_rate(const wma_file *f);
int wma_version(const wma_file *f);            /* 1 or 2 */
uint64_t wma_duration_ms(const wma_file *f);   /* play duration minus preroll, 0 if unknown */
int wma_max_samples(void);                     /* most samples per channel one wma_decode returns */

/* Decodes the next frame into pcm (interleaved signed 16-bit, room for
 * wma_max_samples() * channels). Returns the number of samples per channel,
 * 0 at the end of the stream, or a WMA_ERR_ code. */
int wma_decode(wma_file *f, int16_t *pcm);

void wma_close(wma_file *f);

#endif
