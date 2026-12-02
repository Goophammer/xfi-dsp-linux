/* SPDX-License-Identifier: GPL-2.0 */
/*
 * ct_chlevel.h - per-channel levels of the DSP playback input (2026-11-30), both cards: ct_winplay.c (XtremeGamer) and
 * ct_w2play.c (Titanium) scale each lane of a frame as they copy it into the DSP's playback loop. Lane k = PipeWire's
 * channel k of the X-Fi DSP output (hp: FL FR FC LFE RL RR SL SR, ent51: the first six). Eight ALSA controls
 * "DSP Channel <name> Playback Volume", 0..72 = -30..+6 dB in 0.5 dB steps, 60 = 0 dB (the default: the copy is then
 * untouched, bit for bit). A change glides over one copy (a few ms), so a slider makes no clicks.
 * These are levels of what the apps send, before the DSP: stereo music that CMSS-3D spreads onto the rear speakers is
 * not split by them (its front left/right levels act as a balance).
 */
#ifndef CT_CHLEVEL_H
#define CT_CHLEVEL_H

#include <linux/types.h>
#include <linux/minmax.h>
#include <linux/limits.h>

struct ct_atc;

#define CHLEVEL_LANES	8
#define CHLEVEL_MAX	72		/* +6 dB */
#define CHLEVEL_ZERO	60		/* 0 dB */
#define CHLEVEL_UNITY	65536u		/* 0 dB in 16.16 */

struct ct_chlevel {
	unsigned int val[CHLEVEL_LANES];	/* the controls' values */
	u32 want[CHLEVEL_LANES];		/* their gains, 16.16 (the control writes, the copy reads) */
	u32 now[CHLEVEL_LANES];			/* the gains the last copy ended on (only the copy writes) */
};

/* one copy's gains: constant, or a straight glide from 'now' to 'want' over its frames */
struct ct_chlevel_run {
	s64 g[CHLEVEL_LANES];			/* gain in 16.16 << 16 */
	s64 d[CHLEVEL_LANES];			/* its step per frame */
	u32 lanes;
	bool flat;				/* every lane at 0 dB and staying there: leave the samples alone */
};

int ct_chlevel_create(struct ct_atc *atc, struct ct_chlevel *cl);
void ct_chlevel_begin(struct ct_chlevel *cl, struct ct_chlevel_run *r, u32 lanes, u32 frames);

/* the next frame (d = its lanes in the loop, already copied): every lane times its gain */
static inline void ct_chlevel_frame(struct ct_chlevel_run *r, u32 *d)
{
	if (r->flat)
		return;
	for (u32 k = 0; k < r->lanes; k++) {
		r->g[k] += r->d[k];
		d[k] = (u32)(s32)clamp_t(s64, ((s64)(s32)d[k] * (r->g[k] >> 16)) >> 16, S32_MIN, S32_MAX);
	}
}

#endif
