/*
 *			GPAC - Multimedia Framework C SDK
 *
 *  This file is part of GPAC / WMA decoder filter, based on Rockbox's
 *  fixed-point libwma (https://www.rockbox.org, LGPL-2.1-or-later, itself
 *  derived from FFmpeg's WMA decoder).
 *
 *  Windows Media Audio versions 1 and 2 (format tags 0x160 and 0x161), in
 *  ASF. The whole file arrives as one packet: wma_decode.c reads the ASF
 *  header and data packets itself and feeds the superframes to libwma; this
 *  file only sees GPAC. WMA Pro, Lossless and Voice are other codecs and are
 *  refused.
 *
 *  The output keeps the decoder's delay of one frame (512 to 2048 samples,
 *  after the sample rate) at its start, as Rockbox plays it: ASF carries no
 *  count of samples to trim.
 */

#include <gpac/filters.h>
#include <gpac/constants.h>
#include <string.h>
#include <stdlib.h>

#include "wma_decode.h"

/* output is sent in packets of about one second at 44.1 kHz */
#define WMADEC_PACKET_FRAMES 44100

typedef struct
{
	GF_FilterPid *ipid, *opid;
} GF_WMADecCtx;

static GF_Err wmadec_configure_pid(GF_Filter *filter, GF_FilterPid *pid, Bool is_remove)
{
	GF_WMADecCtx *ctx = (GF_WMADecCtx *)gf_filter_get_udta(filter);
	if (is_remove)
	{
		if (ctx->opid)
		{
			gf_filter_pid_remove(ctx->opid);
			ctx->opid = NULL;
		}
		ctx->ipid = NULL;
		return GF_OK;
	}
	if (!gf_filter_pid_check_caps(pid))
		return GF_NOT_SUPPORTED;

	ctx->ipid = pid;
	gf_filter_pid_set_framing_mode(pid, GF_TRUE);

	if (!ctx->opid)
		ctx->opid = gf_filter_pid_new(filter);

	/* Everything the graph needs is set here, before any data has been read:
	   GPAC resolves the graph from these properties. Rate and channel count
	   are placeholders, corrected in process() once the ASF header is read. */
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_STREAM_TYPE, &PROP_UINT(GF_STREAM_AUDIO));
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_CODECID, &PROP_UINT(GF_CODECID_RAW));
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_AUDIO_FORMAT, &PROP_UINT(GF_AUDIO_FMT_S16));
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_SAMPLE_RATE, &PROP_UINT(44100));
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_TIMESCALE, &PROP_UINT(44100));
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_NUM_CHANNELS, &PROP_UINT(2));
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_CHANNEL_LAYOUT, &PROP_LONGUINT(GF_AUDIO_CH_FRONT_LEFT | GF_AUDIO_CH_FRONT_RIGHT));
	return GF_OK;
}

static GF_Err wmadec_send(GF_WMADecCtx *ctx, const s16 *pcm, u32 frames, u32 channels, u64 cts)
{
	u8 *output;
	GF_FilterPacket *dst_pck = gf_filter_pck_new_alloc(ctx->opid, frames * channels * 2, &output);
	if (!dst_pck)
		return GF_OUT_OF_MEM;
	memcpy(output, pcm, frames * channels * 2);
	gf_filter_pck_set_cts(dst_pck, cts);
	gf_filter_pck_set_duration(dst_pck, frames);
	gf_filter_pck_set_sap(dst_pck, GF_FILTER_SAP_1);
	return gf_filter_pck_send(dst_pck);
}

static const char *wmadec_error(int err)
{
	switch (err)
	{
	case WMA_ERR_NOT_ASF: return "not an ASF file";
	case WMA_ERR_NO_AUDIO: return "no audio stream";
	case WMA_ERR_CODEC: return "the audio stream is not WMA version 1 or 2 (WMA Pro, Lossless and Voice are not supported)";
	case WMA_ERR_TRUNCATED: return "truncated file";
	case WMA_ERR_MEMORY: return "out of memory";
	case WMA_ERR_BUSY: return "another WMA file is being decoded";
	default: return "decoding error";
	}
}

static GF_Err wmadec_process(GF_Filter *filter)
{
	GF_FilterPacket *pck;
	const u8 *data;
	u32 size, channels, sample_rate, pending = 0, errors = 0;
	u64 cts = 0;
	s16 *acc, *frame;
	int err = 0;
	wma_file *wf;
	GF_WMADecCtx *ctx = (GF_WMADecCtx *)gf_filter_get_udta(filter);

	pck = gf_filter_pid_get_packet(ctx->ipid);
	if (!pck)
	{
		if (gf_filter_pid_is_eos(ctx->ipid))
		{
			gf_filter_pid_set_eos(ctx->opid);
			return GF_EOS;
		}
		return GF_OK;
	}
	data = gf_filter_pck_get_data(pck, &size);
	if (!data || !size)
	{
		gf_filter_pid_drop_packet(ctx->ipid);
		return GF_IO_ERR;
	}

	wf = wma_open(data, size, &err);
	if (!wf)
	{
		GF_LOG(GF_LOG_ERROR, GF_LOG_CODEC, ("[WMADec] %s\n", wmadec_error(err)));
		gf_filter_pid_drop_packet(ctx->ipid);
		return (err == WMA_ERR_CODEC) ? GF_NOT_SUPPORTED : GF_NON_COMPLIANT_BITSTREAM;
	}

	channels = (u32)wma_channels(wf);
	sample_rate = (u32)wma_sample_rate(wf);
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_SAMPLE_RATE, &PROP_UINT(sample_rate));
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_TIMESCALE, &PROP_UINT(sample_rate));
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_NUM_CHANNELS, &PROP_UINT(channels));
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_CHANNEL_LAYOUT,
		&PROP_LONGUINT((channels == 1) ? GF_AUDIO_CH_FRONT_CENTER : (GF_AUDIO_CH_FRONT_LEFT | GF_AUDIO_CH_FRONT_RIGHT)));
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_BITRATE, &PROP_UINT((u32)wma_bit_rate(wf)));

	acc = (s16 *)gf_malloc(sizeof(s16) * WMADEC_PACKET_FRAMES * channels);
	frame = (s16 *)gf_malloc(sizeof(s16) * wma_max_samples() * channels);
	if (!acc || !frame)
	{
		if (acc) gf_free(acc);
		if (frame) gf_free(frame);
		wma_close(wf);
		gf_filter_pid_drop_packet(ctx->ipid);
		return GF_OUT_OF_MEM;
	}

	/* Decode frame by frame, gathering the frames into packets of
	   WMADEC_PACKET_FRAMES. A frame that fails is skipped, as players do. */
	for (;;)
	{
		u32 got, off = 0;
		int n = wma_decode(wf, frame);
		if (n == 0)
			break;
		if (n < 0)
		{
			errors++;
			continue;
		}
		got = (u32)n;
		while (got)
		{
			u32 k = WMADEC_PACKET_FRAMES - pending;
			if (k > got)
				k = got;
			memcpy(acc + pending * channels, frame + off * channels, k * channels * sizeof(s16));
			pending += k;
			off += k;
			got -= k;
			if (pending == WMADEC_PACKET_FRAMES)
			{
				wmadec_send(ctx, acc, pending, channels, cts);
				cts += pending;
				pending = 0;
			}
		}
	}
	if (pending)
	{
		wmadec_send(ctx, acc, pending, channels, cts);
		cts += pending;
	}
	if (errors)
		GF_LOG(GF_LOG_WARNING, GF_LOG_CODEC, ("[WMADec] %u frames could not be decoded and were skipped\n", errors));
	gf_free(acc);
	gf_free(frame);
	wma_close(wf);
	gf_filter_pid_drop_packet(ctx->ipid);

	if (!cts)
		return GF_NON_COMPLIANT_BITSTREAM;
	gf_filter_pid_set_eos(ctx->opid);
	return GF_EOS;
}

static const GF_FilterCapability WMADecCaps[] =
	{
		CAP_UINT(GF_CAPS_INPUT, GF_PROP_PID_STREAM_TYPE, GF_STREAM_FILE),
		CAP_STRING(GF_CAPS_INPUT, GF_PROP_PID_FILE_EXT, "wma"),
		CAP_STRING(GF_CAPS_INPUT, GF_PROP_PID_MIME, "audio/x-ms-wma"),
		CAP_UINT(GF_CAPS_OUTPUT, GF_PROP_PID_STREAM_TYPE, GF_STREAM_AUDIO),
		CAP_UINT(GF_CAPS_OUTPUT, GF_PROP_PID_CODECID, GF_CODECID_RAW),
};

GF_FilterRegister WMADecoderRegister = {
	.name = "wmadec",
	GF_FS_SET_DESCRIPTION("WMA decoder")
		GF_FS_SET_HELP("This filter decodes Windows Media Audio versions 1 and 2 in ASF (.wma) using Rockbox's fixed-point libwma.")
			.private_size = sizeof(GF_WMADecCtx),
	SETCAPS(WMADecCaps),
	.configure_pid = wmadec_configure_pid,
	.process = wmadec_process,
};

const GF_FilterRegister *EMSCRIPTEN_KEEPALIVE wmadec_register(GF_FilterSession *session)
{
	return &WMADecoderRegister;
}

#include "filter_register.h"
__attribute__((constructor))
void register_wmadec(void) {
    gf_filter_auto_register("wmadec", wmadec_register);
}
