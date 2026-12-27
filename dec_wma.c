/*
 *			GPAC - Multimedia Framework C SDK
 *
 *  This file is part of GPAC / WMA decoder filter, based on Rockbox's
 *  fixed-point libwma (https://www.rockbox.org, LGPL-2.1-or-later, itself
 *  derived from FFmpeg's WMA decoder).
 *
 *  Windows Media Audio versions 1 and 2, from a demultiplexer (asfdmx) that
 *  gives the WAVEFORMATEX of the stream as decoder configuration. WMA Pro,
 *  Lossless and Voice are other codecs.
 *
 *  libwma gives a frame more at the start than there is to hear, and the
 *  encoder puts another before the sound: both are dropped, so that the sound
 *  starts at the time of the first packet.
 */

#include <gpac/filters.h>
#include <gpac/constants.h>
#include <string.h>
#include <stdlib.h>

#include "wma_decode.h"

typedef struct
{
	GF_FilterPid *ipid, *opid;
	wma_stream *dec;
	s16 *frame;
	u32 channels, rate, timescale;
	u32 skip;	   /* samples left to drop at the start */
	Bool started;
	u64 first, sent; /* time of the first packet, samples sent since */
	u32 nb_errors;
} GF_WMADecCtx;

static void wmadec_close(GF_WMADecCtx *ctx)
{
	wma_close(ctx->dec);
	ctx->dec = NULL;
	gf_free(ctx->frame);
	ctx->frame = NULL;
}

static GF_Err wmadec_configure_pid(GF_Filter *filter, GF_FilterPid *pid, Bool is_remove)
{
	GF_WMADecCtx *ctx = (GF_WMADecCtx *)gf_filter_get_udta(filter);
	const GF_PropertyValue *p;
	int err = 0;

	if (is_remove)
	{
		if (ctx->opid)
			gf_filter_pid_remove(ctx->opid);
		ctx->opid = ctx->ipid = NULL;
		wmadec_close(ctx);
		return GF_OK;
	}
	if (!gf_filter_pid_check_caps(pid))
		return GF_NOT_SUPPORTED;
	p = gf_filter_pid_get_property(pid, GF_PROP_PID_DECODER_CONFIG);
	if (!p || !p->value.data.ptr)
		return GF_NOT_SUPPORTED;

	wmadec_close(ctx);
	ctx->dec = wma_open(p->value.data.ptr, p->value.data.size, &err);
	if (!ctx->dec)
	{
		GF_LOG(GF_LOG_ERROR, GF_LOG_CODEC, ("[WMADec] %s\n", (err == WMA_ERR_BUSY) ? "another WMA stream is being decoded" : (err == WMA_ERR_MEMORY) ? "out of memory" : "not WMA version 1 or 2"));
		return (err == WMA_ERR_MEMORY) ? GF_OUT_OF_MEM : GF_NOT_SUPPORTED;
	}
	ctx->channels = (u32)wma_channels(ctx->dec);
	ctx->rate = (u32)wma_sample_rate(ctx->dec);
	ctx->started = GF_FALSE;
	ctx->frame = (s16 *)gf_malloc(sizeof(s16) * wma_max_samples() * ctx->channels);
	if (!ctx->frame)
		return GF_OUT_OF_MEM;
	p = gf_filter_pid_get_property(pid, GF_PROP_PID_TIMESCALE);
	ctx->timescale = (p && p->value.uint) ? p->value.uint : 1000;

	ctx->ipid = pid;
	gf_filter_pid_set_framing_mode(pid, GF_TRUE);
	if (!ctx->opid)
		ctx->opid = gf_filter_pid_new(filter);
	if (!ctx->opid)
		return GF_OUT_OF_MEM;
	gf_filter_pid_copy_properties(ctx->opid, pid);
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_UNFRAMED, NULL);
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_DECODER_CONFIG, NULL);
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_BITRATE, NULL);
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_STREAM_TYPE, &PROP_UINT(GF_STREAM_AUDIO));
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_CODECID, &PROP_UINT(GF_CODECID_RAW));
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_AUDIO_FORMAT, &PROP_UINT(GF_AUDIO_FMT_S16));
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_SAMPLE_RATE, &PROP_UINT(ctx->rate));
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_TIMESCALE, &PROP_UINT(ctx->rate));
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_NUM_CHANNELS, &PROP_UINT(ctx->channels));
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_CHANNEL_LAYOUT,
		&PROP_LONGUINT((ctx->channels == 1) ? GF_AUDIO_CH_FRONT_CENTER : (GF_AUDIO_CH_FRONT_LEFT | GF_AUDIO_CH_FRONT_RIGHT)));
	return GF_OK;
}

static GF_Err wmadec_send(GF_WMADecCtx *ctx, const s16 *pcm, u32 samples)
{
	const u32 size = samples * ctx->channels * 2;
	GF_FilterPacket *dst;
	u8 *output;

	if (ctx->skip >= samples)
	{
		ctx->skip -= samples;
		return GF_OK;
	}
	dst = gf_filter_pck_new_alloc(ctx->opid, size - ctx->skip * ctx->channels * 2, &output);
	if (!dst)
		return GF_OUT_OF_MEM;
	memcpy(output, pcm + ctx->skip * ctx->channels, size - ctx->skip * ctx->channels * 2);
	samples -= ctx->skip;
	ctx->skip = 0;
	gf_filter_pck_set_cts(dst, ctx->first + ctx->sent);
	gf_filter_pck_set_duration(dst, samples);
	gf_filter_pck_set_sap(dst, GF_FILTER_SAP_1);
	ctx->sent += samples;
	return gf_filter_pck_send(dst);
}

static GF_Err wmadec_process(GF_Filter *filter)
{
	GF_WMADecCtx *ctx = (GF_WMADecCtx *)gf_filter_get_udta(filter);
	GF_FilterPacket *pck;
	const u8 *data;
	GF_Err e = GF_OK;
	u32 size;
	int n;

	if (!ctx->ipid)
		return GF_OK;
	pck = gf_filter_pid_get_packet(ctx->ipid);
	if (!pck)
	{
		if (!gf_filter_pid_is_eos(ctx->ipid))
			return GF_OK;
		if (ctx->started && ctx->dec)
			wmadec_send(ctx, ctx->frame, (u32)wma_flush(ctx->dec, ctx->frame));
		ctx->started = GF_FALSE;
		if (ctx->nb_errors)
			GF_LOG(GF_LOG_WARNING, GF_LOG_CODEC, ("[WMADec] %u frames could not be decoded and were skipped\n", ctx->nb_errors));
		ctx->nb_errors = 0;
		gf_filter_pid_set_eos(ctx->opid);
		return GF_EOS;
	}
	data = gf_filter_pck_get_data(pck, &size);
	if (data && size && ctx->dec)
	{
		if (!ctx->started)
		{
			const u64 cts = gf_filter_pck_get_cts(pck);
			ctx->started = GF_TRUE;
			ctx->first = (cts == GF_FILTER_NO_TS) ? 0 : gf_timestamp_rescale(cts, ctx->timescale, ctx->rate);
			ctx->sent = 0;
			ctx->skip = 2 * (u32)wma_frame_samples(ctx->dec);
		}
		wma_packet(ctx->dec, data, size);
		/* a frame that fails is skipped, as players do */
		while (!e && ((n = wma_decode(ctx->dec, ctx->frame)) != 0))
		{
			if (n < 0)
				ctx->nb_errors++;
			else
				e = wmadec_send(ctx, ctx->frame, (u32)n);
		}
	}
	gf_filter_pid_drop_packet(ctx->ipid);
	return e;
}

static void wmadec_finalize(GF_Filter *filter)
{
	wmadec_close((GF_WMADecCtx *)gf_filter_get_udta(filter));
}

static const GF_FilterCapability WMADecCaps[] =
	{
		CAP_UINT(GF_CAPS_INPUT, GF_PROP_PID_STREAM_TYPE, GF_STREAM_AUDIO),
		CAP_UINT(GF_CAPS_INPUT, GF_PROP_PID_CODECID, GF_4CC('W', 'M', 'A', '1')),
		CAP_UINT(GF_CAPS_INPUT, GF_PROP_PID_CODECID, GF_4CC('W', 'M', 'A', '2')),
		CAP_UINT(GF_CAPS_OUTPUT, GF_PROP_PID_STREAM_TYPE, GF_STREAM_AUDIO),
		CAP_UINT(GF_CAPS_OUTPUT, GF_PROP_PID_CODECID, GF_CODECID_RAW),
};

GF_FilterRegister WMADecoderRegister = {
	.name = "wmadec",
	GF_FS_SET_DESCRIPTION("WMA decoder")
		GF_FS_SET_HELP("This filter decodes Windows Media Audio versions 1 and 2 using Rockbox's fixed-point libwma.")
			.private_size = sizeof(GF_WMADecCtx),
	SETCAPS(WMADecCaps),
	.configure_pid = wmadec_configure_pid,
	.process = wmadec_process,
	.finalize = wmadec_finalize,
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
