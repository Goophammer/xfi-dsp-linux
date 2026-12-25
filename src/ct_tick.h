/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef CT_TICK_H
#define CT_TICK_H

#include <linux/hrtimer.h>
#include <sound/pcm.h>

/*
 * The end of a copy timer's function (ct_winplay, ct_winrec, ct_w2play, ct_w2rec): tell ALSA. The driver's lock is given back before (ALSA's
 * stream lock comes first everywhere), so a stop and a new start can come in between: the start has queued the timer again
 * then, and this older run has nothing to say to the new one. Under the stream lock no trigger runs.
 */
static inline void ct_tick_tell(struct snd_pcm_substream *ss, struct hrtimer *t, bool xrun)
{
	unsigned long flags;

	snd_pcm_stream_lock_irqsave(ss, flags);
	if (snd_pcm_running(ss) && !hrtimer_is_queued(t)) {
		if (xrun)
			snd_pcm_stop(ss, SNDRV_PCM_STATE_XRUN);	/* the trigger only try-cancels this timer: no deadlock */
		else
			snd_pcm_period_elapsed_under_stream_lock(ss);
	}
	snd_pcm_stream_unlock_irqrestore(ss, flags);
}

#endif /* CT_TICK_H */
