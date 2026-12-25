// SPDX-License-Identifier: GPL-2.0
/*
 * ct_w2rec.c - X-Fi Titanium (20K2): ALSA capture from the DSP firmware's recording writer, PCM device 7 "XFi DSP Mic (20K2)".
 * 2026-11-28, test stage. ct_winrec.c (20K1) on the 20K2 path (ct_wm20k2.c):
 *
 * The hp firmware records through ONE memory-writing converter (157) for both the mic and What U Hear ("DSP Recording Source"
 * rewires its inputs). fw_20k1_to_20k2.py relocates its loop to device 0x081af000..0x081b0e00 (960 frames x 2 ch S32, 48 kHz),
 * ct_wm20k2.c maps it before the load, and the firmware starts the writer during the load - it records continuously. A soft
 * hrtimer reads the writer's address (CA) every w2rec_period_us and copies every frame written since the last tick, staying
 * w2rec_behind frames behind (the position runs ahead of memory: 20K1 2026-11-05). On the mic the right channel goes to both
 * sides (w2rec_mono; the 20K1 hp firmware's left mic channel is a copy 12 dB lower - unchecked on the 20K2). Without a
 * recording path the device delivers silence in real time, so PipeWire can open it any time.
 */
#include <linux/hrtimer.h>
#include <linux/ktime.h>
#include <linux/module.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <sound/core.h>
#include <sound/pcm.h>
#include "ctatc.h"
#include "ct_tick.h"
#include "ct_wm20k2.h"
#include "ct_w2fx.h"
#include "ct_w2rec.h"

static unsigned int w2rec_period_us = 2000;
module_param(w2rec_period_us, uint, 0644);
MODULE_PARM_DESC(w2rec_period_us, "20K2 DSP capture: copy interval in microseconds");
static unsigned int w2rec_behind = 64;
module_param(w2rec_behind, uint, 0644);
MODULE_PARM_DESC(w2rec_behind, "20K2 DSP capture: frames to stay behind the writer's position");
static bool w2rec_mono = true;
module_param(w2rec_mono, bool, 0644);
MODULE_PARM_DESC(w2rec_mono, "20K2 DSP capture: recording the mic, the right channel on both sides");

#define W2REC_PCM_DEVICE	7
#define ADDR_MASK		0x0FFFFFFF	/* 28-bit device addresses (flags from bit 28), as ct_w2play.c */

struct w2rec {
	struct ct_atc *atc;
	struct snd_pcm_substream *ss;
	struct hrtimer timer;
	spinlock_t lock;
	bool running, sync, path;
	u32 c_last;
	snd_pcm_uframes_t hw_ptr, period_acc;
	u64 frames, ticks, bad, silent;
	ktime_t t0;
	bool elapsed, mono, hold;
};

static const struct snd_pcm_hardware w2rec_hw = {
	.info		= SNDRV_PCM_INFO_MMAP | SNDRV_PCM_INFO_MMAP_VALID | SNDRV_PCM_INFO_BATCH |
			  SNDRV_PCM_INFO_INTERLEAVED | SNDRV_PCM_INFO_BLOCK_TRANSFER |
			  SNDRV_PCM_INFO_PAUSE | SNDRV_PCM_INFO_RESUME,
	.formats	= SNDRV_PCM_FMTBIT_S32_LE,
	.rates		= SNDRV_PCM_RATE_48000,
	.rate_min	= 48000,
	.rate_max	= 48000,
	.channels_min	= 2,
	.channels_max	= 2,
	.buffer_bytes_max = 512 * 1024,
	.period_bytes_min = 256,
	.period_bytes_max = 128 * 1024,
	.periods_min	= 2,
	.periods_max	= 1024,
};

static void put_frame(struct w2rec *r, struct snd_pcm_runtime *rt, u32 a, u32 b)
{
	u32 *dst = (u32 *)rt->dma_area;

	dst[2 * r->hw_ptr] = a;
	dst[2 * r->hw_ptr + 1] = b;
	if (++r->hw_ptr >= rt->buffer_size)
		r->hw_ptr = 0;
	if (++r->period_acc >= rt->period_size) {
		r->period_acc -= rt->period_size;
		r->elapsed = true;
	}
	r->frames++;
}

/* under the 20K2 loop lock */
static int tick_copy(void *ctx, const struct ct_wm20k2_loop *li)
{
	struct w2rec *r = ctx;
	struct snd_pcm_runtime *rt = r->ss->runtime;
	u32 nloop, ca, c, n, l, rr;

	r->path = li->loop && li->ch && li->la >= li->sa + 4 * li->ch;	/* at least one whole frame (Codex final B4: nloop divides) */
	if (!r->path) {				/* no recording path: silence in real time (signed and capped, ct_winrec.c) */
		/* against ALL frames delivered since the start (Codex B9: 'silent' alone made a later loss of the path catch
		 * up the whole time the real path ran, a buffer per tick) */
		s64 due = ktime_us_delta(ktime_get(), r->t0) * 48 / 1000 - (s64)r->frames;

		n = (u32)clamp_t(s64, due, 0, rt->buffer_size);
		r->silent += n;
		r->sync = true;
		for (u32 i = 0; i < n; i++)
			put_frame(r, rt, 0, 0);
		return 0;
	}
	if (li->ca == 0xFFFFFFFF)
		return -EIO;
	nloop = (li->la - li->sa) / (4 * li->ch);
	ca = li->ca & ADDR_MASK;
	if (ca < 0x1000 || ca == li->la)	/* at the wrap: a bare offset or just past the end = the start (20K1) */
		ca = li->sa;
	if (ca < li->sa || ca >= li->la) {
		r->bad++;
		r->sync = true;
		return 0;
	}
	c = ((ca - li->sa) / (4 * li->ch) + nloop - min(w2rec_behind, nloop / 4)) % nloop;
	if (r->sync) {
		r->sync = false;
		r->c_last = c;
		return 0;
	}
	n = (c + nloop - r->c_last) % nloop;
	if (n >= nloop / 2) {			/* lost track (timer very late): resynchronise */
		r->c_last = c;
		return 0;
	}
	rr = min(1u, li->ch - 1);
	l = r->mono ? rr : 0;
	for (u32 i = 0; i < n; i++) {
		const u32 *f = li->loop + (size_t)r->c_last * li->ch;

		put_frame(r, rt, r->hold ? 0 : f[l], r->hold ? 0 : f[rr]);
		if (++r->c_last >= nloop)
			r->c_last = 0;
	}
	return 0;
}

static enum hrtimer_restart w2rec_tick(struct hrtimer *t)
{
	struct w2rec *r = container_of(t, struct w2rec, timer);
	unsigned long flags;
	bool elapsed;

	/* locked, and never moved while queued: see w2play_tick */
	spin_lock_irqsave(&r->lock, flags);
	if (!r->running || !r->ss || hrtimer_is_queued(t)) {
		spin_unlock_irqrestore(&r->lock, flags);
		return HRTIMER_NORESTART;
	}
	r->ticks++;
	r->elapsed = false;
	r->mono = w2rec_mono && ct_w2fx_rec_mono();
	r->hold = ct_w2fx_rec_hold();
	ct_wm20k2_rec_access(tick_copy, r);
	elapsed = r->elapsed;
	hrtimer_forward_now(t, ns_to_ktime((u64)(w2rec_period_us ? w2rec_period_us : 2000) * 1000));
	spin_unlock_irqrestore(&r->lock, flags);
	if (elapsed)
		ct_tick_tell(r->ss, t, false);
	return HRTIMER_RESTART;
}

static int w2rec_open(struct snd_pcm_substream *ss)
{
	struct w2rec *r = snd_pcm_substream_chip(ss);

	ss->runtime->hw = w2rec_hw;
	r->ss = ss;
	return 0;
}

static int w2rec_close(struct snd_pcm_substream *ss)
{
	struct w2rec *r = snd_pcm_substream_chip(ss);

	hrtimer_cancel(&r->timer);
	r->ss = NULL;
	ct_w2fx_capture(false);			/* (a stop came before, normally) */
	return 0;
}

static int w2rec_prepare(struct snd_pcm_substream *ss)
{
	struct w2rec *r = snd_pcm_substream_chip(ss);

	r->hw_ptr = 0;
	r->period_acc = 0;
	return 0;
}

static int w2rec_trigger(struct snd_pcm_substream *ss, int cmd)
{
	struct w2rec *r = snd_pcm_substream_chip(ss);
	struct device *dev = r->atc->card->dev;
	unsigned long flags;
	u64 us;

	switch (cmd) {
	case SNDRV_PCM_TRIGGER_START:
	case SNDRV_PCM_TRIGGER_RESUME:
	case SNDRV_PCM_TRIGGER_PAUSE_RELEASE:
		spin_lock_irqsave(&r->lock, flags);
		r->sync = true;
		r->frames = r->ticks = r->bad = r->silent = 0;
		r->t0 = ktime_get();
		r->running = true;
		hrtimer_start(&r->timer, ns_to_ktime((u64)w2rec_period_us * 1000), HRTIMER_MODE_REL_SOFT);	/* locked: see the tick */
		spin_unlock_irqrestore(&r->lock, flags);
		ct_w2fx_capture(true);		/* EAX 'Apply to recording' feeds the voice only now */
		dev_info(dev, "X-Fi 20K2 DSP capture: started\n");
		return 0;
	case SNDRV_PCM_TRIGGER_STOP:
	case SNDRV_PCM_TRIGGER_SUSPEND:
	case SNDRV_PCM_TRIGGER_PAUSE_PUSH:
		spin_lock_irqsave(&r->lock, flags);
		r->running = false;
		spin_unlock_irqrestore(&r->lock, flags);
		ct_w2fx_capture(false);
		hrtimer_try_to_cancel(&r->timer);
		us = ktime_us_delta(ktime_get(), r->t0);
		dev_info(dev, "X-Fi 20K2 DSP capture: stopped after %llu ms: %llu frames (%llu/s), %llu of them silence (no path), %llu ticks, %llu bad positions\n",
			 us / 1000, r->frames, us ? r->frames * 1000000ULL / us : 0, r->silent, r->ticks, r->bad);
		return 0;
	default:
		return -EINVAL;
	}
}

static snd_pcm_uframes_t w2rec_pointer(struct snd_pcm_substream *ss)
{
	struct w2rec *r = snd_pcm_substream_chip(ss);

	return READ_ONCE(r->hw_ptr);
}

static const struct snd_pcm_ops w2rec_ops = {
	.open		= w2rec_open,
	.close		= w2rec_close,
	.prepare	= w2rec_prepare,
	.trigger	= w2rec_trigger,
	.pointer	= w2rec_pointer,
};

static void w2rec_pcm_free(struct snd_pcm *pcm)
{
	struct w2rec *r = pcm->private_data;

	if (!r)
		return;
	hrtimer_cancel(&r->timer);
	kfree(r);
}

int ct_w2rec_create(struct ct_atc *atc)
{
	struct snd_pcm *pcm;
	struct w2rec *r;
	int err;

	if (atc->chip_type != ATC20K2)
		return 0;
	r = kzalloc(sizeof(*r), GFP_KERNEL);
	if (!r)
		return -ENOMEM;
	r->atc = atc;
	spin_lock_init(&r->lock);
	hrtimer_setup(&r->timer, w2rec_tick, CLOCK_MONOTONIC, HRTIMER_MODE_REL_SOFT);
	err = snd_pcm_new(atc->card, "XFi DSP Mic (20K2)", W2REC_PCM_DEVICE, 0, 1, &pcm);
	if (err < 0) {
		kfree(r);
		return err;
	}
	pcm->private_data = r;
	pcm->private_free = w2rec_pcm_free;
	strscpy(pcm->name, "XFi DSP Mic (20K2)", sizeof(pcm->name));
	snd_pcm_set_ops(pcm, SNDRV_PCM_STREAM_CAPTURE, &w2rec_ops);
	snd_pcm_set_managed_buffer_all(pcm, SNDRV_DMA_TYPE_VMALLOC, NULL, 0, 0);
	return 0;
}
