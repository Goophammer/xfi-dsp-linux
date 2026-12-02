// SPDX-License-Identifier: GPL-2.0
/*
 * ct_chlevel.c - per-channel levels of the DSP playback input (2026-11-30): the eight ALSA controls and the glide.
 * See ct_chlevel.h. The values live in the card's ct_atc (both playback paths and the controls outlive each other there).
 */
#include <linux/math64.h>
#include <linux/kernel.h>
#include <sound/core.h>
#include <sound/control.h>
#include <sound/tlv.h>
#include "ctatc.h"
#include "ct_chlevel.h"

/* round(65536 * 10^((v / 2 - 30) / 20)), v = 0..72 */
static const u32 chlevel_q16[CHLEVEL_MAX + 1] = {
2072, 2195, 2325, 2463, 2609, 2764, 2927, 3101, 3285, 3479, 3685, 3904, 4135, 4380, 4640, 4915, 5206, 5514, 5841, 6187,
6554, 6942, 7353, 7789, 8250, 8739, 9257, 9806, 10387, 11002, 11654, 12345, 13076, 13851, 14672, 15541, 16462, 17437,
18471, 19565, 20724, 21952, 23253, 24631, 26090, 27636, 29274, 31008, 32846, 34792, 36854, 39037, 41350, 43801, 46396,
49145, 52057, 55142, 58409, 61870, 65536, 69419, 73533, 77890, 82505, 87394, 92572, 98057, 103868, 110022, 116541,
123447, 130762
};
static const DECLARE_TLV_DB_SCALE(chlevel_tlv, -3000, 50, 0);

static const char *const chlevel_names[CHLEVEL_LANES] = {
	"DSP Channel Front Left Playback Volume", "DSP Channel Front Right Playback Volume",
	"DSP Channel Center Playback Volume", "DSP Channel LFE Playback Volume",
	"DSP Channel Rear Left Playback Volume", "DSP Channel Rear Right Playback Volume",
	"DSP Channel Side Left Playback Volume", "DSP Channel Side Right Playback Volume",
};

static int chlevel_info(struct snd_kcontrol *kc, struct snd_ctl_elem_info *ui)
{
	ui->type = SNDRV_CTL_ELEM_TYPE_INTEGER;
	ui->count = 1;
	ui->value.integer.min = 0;
	ui->value.integer.max = CHLEVEL_MAX;
	return 0;
}

static int chlevel_get(struct snd_kcontrol *kc, struct snd_ctl_elem_value *uv)
{
	struct ct_atc *atc = snd_kcontrol_chip(kc);

	uv->value.integer.value[0] = READ_ONCE(atc->chlevel.val[kc->private_value]);
	return 0;
}

static int chlevel_put(struct snd_kcontrol *kc, struct snd_ctl_elem_value *uv)
{
	struct ct_atc *atc = snd_kcontrol_chip(kc);
	struct ct_chlevel *cl = &atc->chlevel;
	unsigned int k = kc->private_value;
	long v = uv->value.integer.value[0];

	if (v < 0 || v > CHLEVEL_MAX)
		return -EINVAL;
	if (v == READ_ONCE(cl->val[k]))
		return 0;
	WRITE_ONCE(cl->val[k], v);
	WRITE_ONCE(cl->want[k], chlevel_q16[v]);	/* the copy glides there */
	return 1;
}

int ct_chlevel_create(struct ct_atc *atc, struct ct_chlevel *cl)
{
	struct snd_kcontrol_new t = {
		.iface = SNDRV_CTL_ELEM_IFACE_MIXER,
		.access = SNDRV_CTL_ELEM_ACCESS_READWRITE | SNDRV_CTL_ELEM_ACCESS_TLV_READ,
		.info = chlevel_info,
		.get = chlevel_get,
		.put = chlevel_put,
		.tlv = { .p = chlevel_tlv },
	};
	int err;

	for (u32 k = 0; k < CHLEVEL_LANES; k++) {
		cl->val[k] = CHLEVEL_ZERO;
		cl->want[k] = cl->now[k] = CHLEVEL_UNITY;
	}
	for (u32 k = 0; k < CHLEVEL_LANES; k++) {
		t.name = chlevel_names[k];
		t.private_value = k;
		err = snd_ctl_add(atc->card, snd_ctl_new1(&t, atc));
		if (err) {
			dev_warn(atc->card->dev, "X-Fi DSP: channel level controls not created (%d)\n", err);
			return err;
		}
	}
	return 0;
}

/* before a copy of 'frames' frames with 'lanes' lanes (called under the playback lock, from the copy only) */
void ct_chlevel_begin(struct ct_chlevel *cl, struct ct_chlevel_run *r, u32 lanes, u32 frames)
{
	r->lanes = min_t(u32, lanes, CHLEVEL_LANES);
	r->flat = true;
	for (u32 k = 0; k < r->lanes; k++) {
		u32 w = READ_ONCE(cl->want[k]), c = cl->now[k];

		r->g[k] = (s64)c << 16;
		r->d[k] = 0;
		if (w != c && frames) {
			r->d[k] = div_s64(((s64)w - c) << 16, frames);
			cl->now[k] = w;			/* where this copy ends */
		}
		if (w != CHLEVEL_UNITY || c != CHLEVEL_UNITY)
			r->flat = false;
	}
}
