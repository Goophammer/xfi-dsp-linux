// SPDX-License-Identifier: GPL-2.0
/*
 * ct_w2play.c - X-Fi Titanium (20K2): ALSA playback into the DSP's playback converter, PCM device 6 "XFi DSP (20K2)".
 * 2026-11-28, test stage (milestone 3 prep). The 20K1's ct_winplay.c, reduced for the 20K2 test path (ct_wm20k2.c):
 *
 * After 'echo load' and 'echo stream' > /sys/kernel/xfi_dsp/winmode20k2 the firmware's playback converter loops a silent
 * buffer in our memory (mapped into the 20K2's VMEM; S32, the firmware's channel count, 48 kHz). A soft hrtimer reads the
 * converter's read address (CA) every w2play_period_us and, for every frame it consumed since the last tick, copies one
 * frame from the ALSA buffer into the loop, w2play_lead_frames ahead of CA. ALSA's clock IS the converter's clock.
 * Stereo streams go to front left/right of the loop (the other lanes stay silent); 8-channel streams are copied as they
 * are, with LFE folded into front left/right as Windows does (ct_winplay.c WINPLAY_LFE_GAIN). Without a running stream
 * the device free-runs at 48 kHz and discards, so PipeWire can open it any time.
 * All loop access goes through ct_wm20k2_loop_access(): the loop can be stopped/freed at any time ('stop', unload).
 *
 *   aplay -D plughw:CARD=XFi,DEV=6 -f S32_LE -c 2 -r 48000 file.wav
 */
#include <linux/hrtimer.h>
#include <linux/ktime.h>
#include <linux/module.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/string.h>
#include <sound/core.h>
#include <sound/pcm.h>
#include "ctatc.h"
#include "ct_tick.h"
#include "ct_wm20k2.h"
#include "ct_w2play.h"
#include "ct_w2fx.h"

static unsigned int w2play_period_us = 2000;
module_param(w2play_period_us, uint, 0644);
MODULE_PARM_DESC(w2play_period_us, "20K2 DSP playback: copy interval in microseconds");

static unsigned int w2play_lead_frames = 256;
module_param(w2play_lead_frames, uint, 0644);
MODULE_PARM_DESC(w2play_lead_frames, "20K2 DSP playback: frames written ahead of the converter's read address");

#define W2PLAY_PCM_DEVICE	6
#define ADDR_MASK		0x0FFFFFFF	/* 20K2 device addresses have 28 bits (the loop is at 0x081a7000); flags start at bit 28
						 * (CA 0x281ad740 seen). The 20K1 mask 0x03FFFFFF cut bit 27: every position 'bad' (2026-11-28 01:36) */
#define LFE_GAIN		123444		/* 1.884 in 16.16, as ct_winplay.c */

/*
 * 5.1 / 7.1 input with a stereo route (firmwares with "DSP Route Input", ct_winplay.c's WINPLAY_* port, 2026-11-29): the sound is
 * surround when any lane but front left/right carries something (above -84 dB), and stereo again after W2PLAY_STEREO_AFTER frames
 * without; LFE then stays on its lane (the speakers' sub). 0 auto, 1 always stereo, 2 always surround.
 */
static unsigned int w2play_input;
module_param(w2play_input, uint, 0644);
MODULE_PARM_DESC(w2play_input, "20K2 DSP playback, 5.1/7.1 input: 0 = route by the sound (default), 1 = stereo, 2 = surround");
#define W2PLAY_MULTI_MIN	(1u << 17)
#define W2PLAY_STEREO_AFTER	72000

struct w2play {
	struct ct_atc *atc;
	struct snd_pcm_substream *ss;
	struct hrtimer timer;
	spinlock_t lock;
	bool running, synced;
	u32 ch;				/* ALSA stream channels (2 or the loop's) */
	u32 c_last, w;			/* converter position / our write position, frames within the loop */
	snd_pcm_uframes_t hw_ptr, period_acc;
	u64 frames, ticks, resyncs, bad, free_frames;
	ktime_t t0;
	/* per tick, filled by tick_copy under the loop lock */
	u32 n;
	bool elapsed;
	bool surround;
	u32 quiet;			/* frames since a lane other than front left/right carried something */
	bool warned;			/* this stream's width no longer fits the loop (a mode switch): said once */
	bool xrun;			/* ... and the client told once (an XRUN, outside the locks) */
	unsigned int chs[3];		/* the channel counts offered at open (constraint list, lives with the device) */
	struct snd_pcm_hw_constraint_list cl;
};

static const struct snd_pcm_hardware w2play_hw = {
	.info		= SNDRV_PCM_INFO_MMAP | SNDRV_PCM_INFO_MMAP_VALID | SNDRV_PCM_INFO_BATCH |
			  SNDRV_PCM_INFO_INTERLEAVED | SNDRV_PCM_INFO_BLOCK_TRANSFER |
			  SNDRV_PCM_INFO_PAUSE | SNDRV_PCM_INFO_RESUME,
	.formats	= SNDRV_PCM_FMTBIT_S32_LE,
	.rates		= SNDRV_PCM_RATE_48000,
	.rate_min	= 48000,
	.rate_max	= 48000,
	.channels_min	= 2,
	.channels_max	= 8,
	.buffer_bytes_max = 512 * 1024,
	.period_bytes_min = 256,
	.period_bytes_max = 128 * 1024,
	.periods_min	= 2,
	.periods_max	= 1024,
};

static void advance(struct w2play *p, struct snd_pcm_runtime *rt, u32 n)
{
	p->hw_ptr = (p->hw_ptr + n) % rt->buffer_size;
	p->period_acc += n;
	while (p->period_acc >= rt->period_size) {
		p->period_acc -= rt->period_size;
		p->elapsed = true;
	}
	p->frames += n;
}

/* under the 20K2 loop lock: consume what the converter read since the last tick */
static int tick_copy(void *ctx, const struct ct_wm20k2_loop *li)
{
	struct w2play *p = ctx;
	struct snd_pcm_runtime *rt = p->ss->runtime;
	u32 nloop, ca, c, n;
	const u32 *src = (const u32 *)rt->dma_area;
	bool route, multi = false;
	bool geo = li->loop && li->ch && li->la >= li->sa + 4 * li->ch;	/* a usable loop: nloop >= 1 (Codex final B4) */
	struct ct_chlevel_run lv;		/* per-channel levels (ct_chlevel.c) */

	if (!geo || (p->ch != 2 && p->ch != li->ch)) {	/* no stream (or channel mismatch): free-run, discard */
		if (geo && !p->warned) {
			p->warned = true;
			p->xrun = true;
			dev_warn_ratelimited(p->atc->card->dev, "X-Fi 20K2 DSP playback: a %u-channel stream on a %u-channel firmware (mode changed) - discarded, reopen the device\n",
					     p->ch, li->ch);
		}
		p->synced = false;
		/* against all frames advanced since the start, real ones too (Codex B9: free_frames alone caught up the time a
		 * real stream had already covered, a buffer per tick) */
		n = (u32)clamp_t(s64, ktime_us_delta(ktime_get(), p->t0) * 48 / 1000 - (s64)p->frames,
				 0, rt->buffer_size);
		p->free_frames += n;
		advance(p, rt, n);
		return 0;
	}
	nloop = (li->la - li->sa) / (4 * li->ch);
	ca = li->ca & ADDR_MASK;
	if (li->ca == 0xFFFFFFFF)
		return -EIO;
	if (ca < li->sa || ca >= li->la) {			/* at the wrap: treat as the loop start */
		if (ca < 0x1000 || ca == li->la)
			ca = li->sa;
		else {
			p->bad++;
			return 0;
		}
	}
	c = (ca - li->sa) / (4 * li->ch);
	if (!p->synced) {
		p->synced = true;
		p->c_last = c;
		p->w = (c + w2play_lead_frames) % nloop;
		return 0;
	}
	n = (c + nloop - p->c_last) % nloop;
	if (n >= nloop / 2) {					/* lost track: timer very late / converter restarted */
		p->resyncs++;
		p->c_last = c;
		p->w = (c + w2play_lead_frames) % nloop;
		return 0;
	}
	p->c_last = c;
	/* hp (8 ch) too, as ct_winplay.c (2026-11-29): with only ent51 routed, a game's real 7.1 front pair stayed on hp's
	 * stereo route (CMSS-3D Level spread it). The old 'PipeWire upmixes stereo' reason was wrong: PipeWire 1.6 leaves
	 * stereo on FL/FR of an 8-ch sink (measured), so music stays stereo. The LFE fold below = firmwares without the route. */
	route = li->ch >= 6 && ct_w2fx_route_input();
	ct_chlevel_begin(&p->atc->chlevel, &lv, p->ch == 2 ? 2 : li->ch, n);
	for (u32 i = 0; i < n; i++) {
		u32 *d = li->loop + (size_t)p->w * li->ch;
		const u32 *f = src + (size_t)((p->hw_ptr + i) % rt->buffer_size) * p->ch;

		if (p->ch == 2) {
			d[0] = f[0];
			d[1] = f[1];
			ct_chlevel_frame(&lv, d);
		} else {
			for (u32 k = 0; k < li->ch; k++)
				d[k] = f[k];
			ct_chlevel_frame(&lv, d);	/* before the LFE fold: the LFE level counts there too */
			if (route) {
				for (u32 k = 2; k < li->ch && !multi; k++)
					multi = (u32)((s32)f[k] ^ ((s32)f[k] >> 31)) > W2PLAY_MULTI_MIN;
			} else if (li->ch == 8) {			/* FL FR FC LFE ...: LFE into the fronts */
				s64 lfe = ((s64)(s32)d[3] * LFE_GAIN) >> 16;

				d[0] = (u32)(s32)clamp_t(s64, (s64)(s32)d[0] + lfe, S32_MIN, S32_MAX);
				d[1] = (u32)(s32)clamp_t(s64, (s64)(s32)d[1] + lfe, S32_MIN, S32_MAX);
				d[3] = 0;
			}
		}
		if (++p->w >= nloop)
			p->w = 0;
	}
	advance(p, rt, n);
	if (route) {
		unsigned int in = READ_ONCE(w2play_input);

		if (multi)
			p->quiet = 0;
		else if (p->quiet < W2PLAY_STEREO_AFTER)
			p->quiet += n;
		p->surround = in ? in == 2 : multi || (p->surround && p->quiet < W2PLAY_STEREO_AFTER);
		ct_w2fx_surround(p->surround);
	}
	return 0;
}

/* under the 20K2 loop lock: the loop silent (a stream ended: otherwise the converter repeats its last 21 ms forever) */
static int loop_clear(void *ctx, const struct ct_wm20k2_loop *li)
{
	if (li->loop && li->la > li->sa)
		memset(li->loop, 0, li->la - li->sa);
	return 0;
}

static enum hrtimer_restart w2play_tick(struct hrtimer *t)
{
	struct w2play *p = container_of(t, struct w2play, timer);
	unsigned long flags;
	bool elapsed, xrun;

	/* A pause and its release can both come while an older run of this function still works (the trigger can't wait for it). The
	 * timer is then queued again, and moving a queued timer's time breaks the kernel's timer queue. So under the lock: the
	 * start queues it, and a run that finds it queued leaves it alone; the next time is set before the lock is given back. */
	spin_lock_irqsave(&p->lock, flags);
	if (!p->running || !p->ss || hrtimer_is_queued(t)) {
		spin_unlock_irqrestore(&p->lock, flags);
		return HRTIMER_NORESTART;
	}
	p->ticks++;
	p->elapsed = false;
	ct_wm20k2_loop_access(tick_copy, p);
	elapsed = p->elapsed;
	xrun = p->xrun;
	p->xrun = false;
	if (!xrun)
		hrtimer_forward_now(t, ns_to_ktime((u64)(w2play_period_us ? w2play_period_us : 2000) * 1000));
	spin_unlock_irqrestore(&p->lock, flags);
	if (xrun) {				/* the mode changed under an open stream: make the client notice (Codex B9) */
		ct_tick_tell(p->ss, t, true);
		return HRTIMER_NORESTART;
	}
	if (elapsed)
		ct_tick_tell(p->ss, t, false);
	return HRTIMER_RESTART;
}

static int w2play_open(struct snd_pcm_substream *ss)
{
	struct w2play *p = snd_pcm_substream_chip(ss);
	u32 ch = ct_wm20k2_play_channels();
	int e;

	ss->runtime->hw = w2play_hw;
	/* stereo or the running firmware's width only (Codex B9: 2..8 were offered, and a width the loop doesn't have was
	 * accepted and discarded silently); before a DSP load: stereo, 6 or 8 */
	p->cl.list = p->chs;
	p->chs[0] = 2;
	if (ch == 2) {
		p->cl.count = 1;		/* a stereo firmware: stereo only (Codex B9: it took the 'no load' branch) */
	} else if (ch) {
		p->chs[1] = ch;
		p->cl.count = 2;
	} else {
		p->chs[1] = 6;
		p->chs[2] = 8;
		p->cl.count = 3;
	}
	p->cl.mask = 0;
	e = snd_pcm_hw_constraint_list(ss->runtime, 0, SNDRV_PCM_HW_PARAM_CHANNELS, &p->cl);
	if (e < 0)
		return e;
	p->ss = ss;
	return 0;
}

static int w2play_close(struct snd_pcm_substream *ss)
{
	struct w2play *p = snd_pcm_substream_chip(ss);

	hrtimer_cancel(&p->timer);
	p->ss = NULL;
	return 0;
}

static int w2play_prepare(struct snd_pcm_substream *ss)
{
	struct w2play *p = snd_pcm_substream_chip(ss);

	p->ch = ss->runtime->channels;
	p->hw_ptr = 0;
	p->period_acc = 0;
	return 0;
}

static int w2play_trigger(struct snd_pcm_substream *ss, int cmd)
{
	struct w2play *p = snd_pcm_substream_chip(ss);
	struct device *dev = p->atc->card->dev;
	unsigned long flags;
	u64 us;

	switch (cmd) {
	case SNDRV_PCM_TRIGGER_START:
	case SNDRV_PCM_TRIGGER_RESUME:
	case SNDRV_PCM_TRIGGER_PAUSE_RELEASE:
		spin_lock_irqsave(&p->lock, flags);
		p->synced = false;
		p->frames = p->ticks = p->resyncs = p->bad = p->free_frames = 0;
		p->quiet = W2PLAY_STEREO_AFTER;	/* a new stream starts as stereo until its other lanes carry something */
		p->warned = false;
		p->xrun = false;
		p->surround = false;
		p->t0 = ktime_get();
		p->running = true;
		hrtimer_start(&p->timer, ns_to_ktime((u64)w2play_period_us * 1000), HRTIMER_MODE_REL_SOFT);	/* locked: see the tick */
		spin_unlock_irqrestore(&p->lock, flags);
		dev_info(dev, "X-Fi 20K2 DSP playback: started (%u ch, lead %u frames, tick %u us)\n",
			 p->ch, w2play_lead_frames, w2play_period_us);
		return 0;
	case SNDRV_PCM_TRIGGER_STOP:
	case SNDRV_PCM_TRIGGER_SUSPEND:
	case SNDRV_PCM_TRIGGER_PAUSE_PUSH:
		spin_lock_irqsave(&p->lock, flags);
		p->running = false;
		spin_unlock_irqrestore(&p->lock, flags);
		hrtimer_try_to_cancel(&p->timer);
		ct_wm20k2_loop_access(loop_clear, NULL);
		us = ktime_us_delta(ktime_get(), p->t0);
		dev_info(dev, "X-Fi 20K2 DSP playback: stopped after %llu ms: %llu frames (%llu/s), %llu discarded, %llu ticks, %llu resyncs, %llu bad positions\n",
			 us / 1000, p->frames, us ? p->frames * 1000000ULL / us : 0, p->free_frames, p->ticks, p->resyncs, p->bad);
		return 0;
	default:
		return -EINVAL;
	}
}

static snd_pcm_uframes_t w2play_pointer(struct snd_pcm_substream *ss)
{
	struct w2play *p = snd_pcm_substream_chip(ss);

	return READ_ONCE(p->hw_ptr);
}

static const struct snd_pcm_ops w2play_ops = {
	.open		= w2play_open,
	.close		= w2play_close,
	.prepare	= w2play_prepare,
	.trigger	= w2play_trigger,
	.pointer	= w2play_pointer,
};

static void w2play_pcm_free(struct snd_pcm *pcm)
{
	struct w2play *p = pcm->private_data;

	if (!p)
		return;
	hrtimer_cancel(&p->timer);
	kfree(p);
}

int ct_w2play_create(struct ct_atc *atc)
{
	struct snd_pcm *pcm;
	struct w2play *p;
	int err;

	if (atc->chip_type != ATC20K2)
		return 0;
	p = kzalloc(sizeof(*p), GFP_KERNEL);
	if (!p)
		return -ENOMEM;
	p->atc = atc;
	spin_lock_init(&p->lock);
	hrtimer_setup(&p->timer, w2play_tick, CLOCK_MONOTONIC, HRTIMER_MODE_REL_SOFT);
	err = snd_pcm_new(atc->card, "XFi DSP (20K2)", W2PLAY_PCM_DEVICE, 1, 0, &pcm);
	if (err < 0) {
		kfree(p);
		return err;
	}
	pcm->private_data = p;
	pcm->private_free = w2play_pcm_free;
	strscpy(pcm->name, "XFi DSP (20K2)", sizeof(pcm->name));
	snd_pcm_set_ops(pcm, SNDRV_PCM_STREAM_PLAYBACK, &w2play_ops);
	snd_pcm_set_managed_buffer_all(pcm, SNDRV_DMA_TYPE_VMALLOC, NULL, 0, 0);
	ct_w2fx_jack_create(atc);			/* with the card: PipeWire probes jacks only once */
	ct_chlevel_create(atc, &atc->chlevel);		/* 'DSP Channel ...' levels (a failure only loses them) */
	return 0;
}
