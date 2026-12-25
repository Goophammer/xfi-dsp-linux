/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef CT_SPDIF_H
#define CT_SPDIF_H

#include <linux/slab.h>
#include <linux/types.h>
#include <linux/unaligned.h>

/* 48 kHz PCM experiment, enabled by default in dev; no non-PCM. */
extern bool winmode_spdif;

struct ct_spdif_layout {
	u32 ingress[16];
	bool input, output;
};

static inline u32 ct_spdif_ingress_addr(bool k2, unsigned int pair, unsigned int i)
{
	unsigned int slot = (pair == 4 ? 0x200 : 0x080) + 0x80 * (i / 8) + 0x10 * (i % 8);

	return (k2 ? 0x130000 : 0x140000) + 8 * slot;
}

/* Verify the last writes, not just a matching write somewhere in the trace.
 * Reference: native 20K2 XP trace 20261127_221212, 38s; 20K1 hp/ent51.
 * The 20K2 image still has 20K1 operands; also accept a corrected image.
 * May sleep. Without memory for the table: no S/PDIF, like an unknown layout.
 */
static inline void ct_spdif_check(struct ct_spdif_layout *l, const u8 *d,
				 size_t end, bool k2, unsigned int pair)
{
	u32 *map, ctl[2] = { 0 }, seen = 0, hi_seen = 0, hi[16] = { 0 }, aim[2] = { 0 };
	u32 src = k2 ? 0x1a0000 : 0x1b0000;
	u32 out = k2 ? 0x1b5000 : 0x1c5080;
	u32 mix = k2 ? 0x130000 : 0x140000;
	u32 tx_ctl[2] = { 0 }, tx_lo[2] = { 0 }, tx_hi[2] = { 0 }, tx_seen = 0;
	unsigned int base = pair == 4 ? 0x200 : 0x080;

	*l = (struct ct_spdif_layout){ };
	map = kcalloc(256, sizeof(*map), GFP_KERNEL);	/* 1 KB: too much for the stack (Ubuntu warns above 1024 bytes) */
	if (!map)
		return;
	for (size_t p = 32; p + 8 <= end; p += 8) {
		u32 op = get_unaligned_le32(d + p);
		u32 a = op & 0xfffffff, v = get_unaligned_le32(d + p + 4);

		if (op >> 28 != 1)
			continue;
		if (a >= src + 8 && a < src + 0x10000 && (a & 0xff) == 8)
			map[(a - src) / 0x100] = v;
		for (unsigned int i = 0; i < 2; i++) {
			if (a == src + (pair + i) * 0x100)
				ctl[i] = v;
			if (a == out + 4 * i)
				aim[i] = v;
			if (a == src + i * 0x100)
				tx_ctl[i] = v;
			if (a == mix + 8 * (0x71 + 2 * i)) {
				tx_lo[i] = v;
				tx_seen |= 1u << i;
			}
			if (a == mix + 8 * (0x71 + 2 * i) + 4) {
				tx_hi[i] = v;
				tx_seen |= 4u << i;
			}
		}
		for (unsigned int i = 0; i < 16; i++)
			if (a == ct_spdif_ingress_addr(k2, pair, i)) {
				l->ingress[i] = v;
				seen |= 1u << i;
			} else if (a == ct_spdif_ingress_addr(k2, pair, i) + 4) {
				hi[i] = v;
				hi_seen |= 1u << i;
			}
	}
	/* The output (corrected 2026-12-22, first cable test): slots 0x71/0x73 = converters 0/1, which bring the DSP's finished
	 * sound, mixed to stereo and after DSP Master, from 192 to 48 kHz. (Checked here before: 0x600/0x610 and converters 6/7,
	 * the stereo stream's way INTO the DSP.) Its level and mix gains: the recipes' post writes (spdif_out_recipe.py). */
	l->output = aim[0] == (k2 ? 0x00010071 : 0x00210071) &&
		    aim[1] == 0x00300073 && tx_ctl[0] == 0x504 && tx_ctl[1] == 0x104 &&
		    tx_seen == 15 && tx_lo[0] == 0x70000011 && tx_lo[1] == 0x70000111 &&
		    !tx_hi[0] && !tx_hi[1];
	for (unsigned int i = 0; i < 2; i++) {
		bool mapped = false;

		for (unsigned int j = 0; j < 256; j++)
			if ((map[j] & 0xfff) == 0x10 + 0x40 * i && map[j] >> 24 == i)	/* (not slot 0: unset entries read 0) */
				mapped = true;
		l->output &= mapped;
	}
	l->input = seen == 0xffff && hi_seen == 0xffff && ctl[0] == 0x524 && ctl[1] == 0x124;
	for (unsigned int i = 0; i < 16 && l->input; i++) {
		u32 x = (l->ingress[i] >> 4) & 0x3fff;
		u32 old = (pair == 4 ? 0x095 : 0x015) + 8 * (i / 8) + 0x200 * (i % 8);
		u32 new = 0x005 + 0x80 * (i / 8) + 0x100 * (i % 8);
		u32 slot = base + 0x80 * (i / 8) + 0x10 * (i % 8);
		bool mapped = false;

		for (unsigned int j = 0; j < 256; j++)
			if ((map[j] & 0xfff) == slot && map[j] >> 24 == pair + i / 8)
				mapped = true;
		if (!mapped || hi[i] || (l->ingress[i] & ~(0x3fffu << 4)) != 0x70000001 ||
		    (x != old && (!k2 || x != new)))
			l->input = false;
	}
	kfree(map);
}

/* Candidate dry capture route, four output phases, like the verified Line-In
 * route. Digital channel order and rate still need an external signal test. */
static inline u32 ct_spdif_tap(unsigned int pair, unsigned int i)
{
	u32 x = (pair + i / 4) * 0x10 + 1 + 0x400 * (i % 4);

	return 0x70000001 | (x << 4);
}
#endif
