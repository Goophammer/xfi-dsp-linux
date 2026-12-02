// SPDX-License-Identifier: GPL-2.0
/*
 * ct_micmon.c - Mic Monitor level (2026-11-30): the gains, the ramp step and the check of the firmware's Mic Monitor
 * switch. See ct_micmon.h.
 */
#include <linux/kernel.h>
#include "ct_micmon.h"

#define MM_OP_WRITE	1
#define MM_UNITY	0x01000000	/* 1.0 in 8.24: Creative's 'on' target */
#define MM_STEP		0x2c30		/* Creative's 'on' ramp step (its first, from 0) */
#define MM_DOWN		0x8000
#define MM_STEP_TICKS	336		/* Windows' slider: each change over 336 ticks (~7 ms) */
#define MM_ON_TICKS	(MM_UNITY / MM_STEP)	/* Creative's 'on': 0 -> 1.0 with 0x2c30 = 1483 ticks */

/* analysis/micmon/gain_table.py: (v - 80) / 2 dB in 8.24 */
static const u32 mm_gain[CT_MICMON_MAX + 1] = {
	0x00028f5c, 0x0002b631, 0x0002df53, 0x00030ae6, 0x0003390d, 0x000369f0,
	0x00039db8, 0x0003d493, 0x00040ead, 0x00044c39, 0x00048d6a, 0x0004d278,
	0x00051b9d, 0x00056919, 0x0005bb2b, 0x0006121a, 0x00066e31, 0x0006cfbc,
	0x0007370e, 0x0007a480, 0x0008186e, 0x0008933b, 0x0009154e, 0x00099f17,
	0x000a3109, 0x000acba1, 0x000b6f63, 0x000c1cd8, 0x000cd495, 0x000d9734,
	0x000e655c, 0x000f3fbb, 0x0010270b, 0x00111c0f, 0x00121f98, 0x00133282,
	0x001455b6, 0x00158a2b, 0x0016d0e7, 0x00182aff, 0x0019999a, 0x001b1ded,
	0x001cb943, 0x001e6cf8, 0x00203a7e, 0x0022235e, 0x00242935, 0x00264dbb,
	0x002892c2, 0x002afa36, 0x002d8622, 0x003038af, 0x00331427, 0x00361af6,
	0x00394faf, 0x003cb509, 0x00404de6, 0x00441d54, 0x0048268e, 0x004c6d01,
	0x0050f44e, 0x0055c04c, 0x005ad50d, 0x006036e1, 0x0065ea5a, 0x006bf44d,
	0x007259db, 0x00792071, 0x00804dce, 0x0087e80b, 0x008ff59a, 0x00987d50,
	0x00a1866c, 0x00ab1896, 0x00b53bef, 0x00bff911, 0x00cb5918, 0x00d765ac,
	0x00e42905, 0x00f1adf9, 0x01000000,
};

static u32 op_addr(const u32 *ops, u32 k)
{
	return ops[2 * k] & 0x0FFFFFFF;
}

/*
 * Creative's 'on' (hp, ent51): per channel target 0, step 0, current 0, target 1.0, step 0x2c30 - left, then right - and
 * after that only fade steps to those six addresses with targets 0 or 1.0 (Windows' recorded ramp)
 */
bool ct_micmon_fit(const u32 *on_ops, u32 n, struct ct_micmon *m)
{
	if (n < 10)
		return false;
	for (u32 k = 0; k < n; k++)
		if (on_ops[2 * k] >> 28 != MM_OP_WRITE)
			return false;
	for (int ch = 0; ch < 2; ch++) {
		const u32 b = 5 * ch;

		m->tgt[ch] = op_addr(on_ops, b);
		m->step[ch] = op_addr(on_ops, b + 1);
		m->cur[ch] = op_addr(on_ops, b + 2);
		if (on_ops[2 * b + 1] || on_ops[2 * (b + 1) + 1] || on_ops[2 * (b + 2) + 1] ||
		    op_addr(on_ops, b + 3) != m->tgt[ch] || on_ops[2 * (b + 3) + 1] != MM_UNITY ||
		    op_addr(on_ops, b + 4) != m->step[ch] || on_ops[2 * (b + 4) + 1] != MM_STEP ||
		    (m->tgt[ch] & 3) || (m->step[ch] & 3) || (m->cur[ch] & 3))
			return false;
	}
	if (m->tgt[0] == m->tgt[1])
		return false;
	for (u32 k = 10; k < n; k++) {
		u32 a = op_addr(on_ops, k), v = on_ops[2 * k + 1];
		bool t = a == m->tgt[0] || a == m->tgt[1];

		if (!t && a != m->step[0] && a != m->step[1] && a != m->cur[0] && a != m->cur[1])
			return false;
		if (t && v != MM_UNITY && v)
			return false;
	}
	return true;
}

u32 ct_micmon_gain(unsigned int v)
{
	return mm_gain[min_t(unsigned int, v, CT_MICMON_MAX)];
}

u32 ct_micmon_step(u32 from, u32 to)
{
	u32 d = to > from ? to - from : from - to;

	return clamp_t(u32, d / MM_STEP_TICKS, 1, 0x7fff) | (to < from ? MM_DOWN : 0);
}

u32 ct_micmon_on_step(u32 to)
{
	return clamp_t(u32, to / MM_ON_TICKS, 1, 0x7fff);
}
