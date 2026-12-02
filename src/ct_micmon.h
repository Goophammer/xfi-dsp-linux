/* SPDX-License-Identifier: GPL-2.0 */
/*
 * ct_micmon.h - Mic Monitor level (2026-11-30), both cards: ct_winmode.c (XtremeGamer) and ct_w2fx.c (Titanium).
 * User: 'in Windows Mic Monitor has its own slider, in Linux it was controlled by Mic Boost' (the input chip's gain, which
 * also raises the recording). The firmware's "DSP Mic Monitor Playback Switch" ramps two DSP params (left/right; 0xae/0xaf
 * in the hp and ent51 loads), each a target, a ramp step per tick (15 bits, bit 15 = down) and a current value: 'on' starts
 * them at 0 and ramps to 1.0 (8.24), 'off' ramps to 0; Windows' recorded fade steps follow.
 * Windows' slider (sndvol 'Microphone' playback, the game4 trace, analysis/micmon/monitor_writes.py): the same two params,
 * -40..0 dB in exact 0.5 dB steps (the very bottom 1 LSB = silence); switching on at a level = the same start with that level
 * as the target; a step = freeze at the old value (step 0, current = old), then the new target with |delta| / 336 per tick
 * (~7 ms). "DSP Mic Monitor Playback Volume" does the same: 0..80 = -40..0 dB, 80 (0 dB, the default) = Creative's states
 * unchanged. The addresses come from the firmware's own 'on' state (ct_micmon_fit), so both cards' address maps work.
 */
#ifndef CT_MICMON_H
#define CT_MICMON_H

#include <linux/types.h>

#define CT_MICMON_SWITCH	"DSP Mic Monitor Playback Switch"
#define CT_MICMON_LEVEL		"DSP Mic Monitor Playback Volume"
#define CT_MICMON_MAX		80		/* 0 dB */
#define CT_MICMON_ZERO		80		/* 0 dB = Creative's 'on' (the default) */
#define CT_MICMON_TLV_MIN	-4000		/* -40 dB, 0.5 dB per step (DECLARE_TLV_DB_SCALE) */

struct ct_micmon {
	u32 tgt[2], step[2], cur[2];		/* per channel: the param's target, ramp step and current-value addresses */
};

/* the switch's 'on' state (n op pairs): true and the addresses if it is Creative's Mic Monitor as known */
bool ct_micmon_fit(const u32 *on_ops, u32 n, struct ct_micmon *m);
/* the gain (8.24) of level v (clamped to 0..CT_MICMON_MAX) */
u32 ct_micmon_gain(unsigned int v);
/* the ramp step word from 'from' to 'to' (8.24) as Windows' slider: |delta| / 336 per tick, bit 15 when it goes down */
u32 ct_micmon_step(u32 from, u32 to);
/* the step word of switching on (from 0) to 'to': as Creative's 'on' to 1.0, ~1483 ticks */
u32 ct_micmon_on_step(u32 to);

#endif
