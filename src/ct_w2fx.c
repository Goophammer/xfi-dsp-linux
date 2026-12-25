// SPDX-License-Identifier: GPL-2.0-only
/*
 * ct_w2fx.c - X-Fi Titanium (20K2): the DSP firmware's effect controls as ALSA controls (milestone 4, 2026-11-28, test stage).
 *
 * The 20K2 test firmware (analysis/tools/fw_20k1_to_20k2.py) carries the 20K1 hp firmware's controls with their register
 * writes moved to 20K2 addresses (same v2 layout: name[44], n_states word, per state label[16], n_ops word, ops). After each
 * successful 'load' (ct_wm20k2.c) they are parsed here; the first load registers them. A value set while no DSP runs (or
 * during a load) is kept and written after the next load.
 *
 * This is a SUBSET of ct_winmode.c (the 20K1's controls, 2300 lines of refinements). Registered: Master, Crystalizer, SVM,
 * CMSS-3D switch + level, EQ preset + level, Bass Boost switch + level, EAX switch/level/preset/modulation (15). Ported
 * refinements:
 *   - Bass Boost switch: fades first, pause, coefficients only (never the filters' memory words: a pop), the jumps after
 *     a hold (ct_winmode.c wm_bass_switch_write); the level walks one recorded state per 100 ms while it is on
 *   - EAX: the level is written only while EAX is on, and again when it goes on (EAX Audio stays on, the start state)
 *   - an EAX preset moves the Mod Depth/Rate sliders to its values (wm_eax_sync)
 *   - a CMSS-3D switch resets the CMSS/EAX sliders' parameters: written again (wm_follows_cmss)
 * 2026-11-28 later: recording controls (Recording Source, What U Hear Level, Mic volume, Mic Monitor), the RAW controls
 * (hidden, iface CARD: tray-computed EQ bank, EAX room, the voice effects' settings), the voice effects and CMSS-3D Type
 * (DSP task commands through ct_wm20k2_task, as ct_winmode.c wm_voice_apply / wm_spk_apply), Mic Boost (the ADC's gain).
 * 2026-11-30: the Bass Boost cutoff (ct_winmode.c's formula: computed sections, the cutoff walks x1.2 per step) and EAX in
 * the recording (ct_winmode.c wm_eax_route: EAX Audio/Mic/Recording switches + Recording Level).
 * 2026-11-30 later: SVM Strength (ct_svm.h: the make-up gain and the slope per strength, written while SVM is on); SVM Scout
 * Mode (strength 150 + a release as fast as the attack); Mic Monitor level (ct_micmon.h, -40..0 dB as Windows' slider).
 * NOT yet: the 20K1 sub level's glides.
 *
 * Addresses: the 20K1's parameter engine 0x150000-0x15BFFF and the filter coefficients 0x198000-0x19BFFF are 0x10000 lower.
 */
#include <linux/delay.h>
#include <linux/math64.h>
#include <linux/bitmap.h>
#include <linux/mutex.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/unaligned.h>
#include <linux/workqueue.h>
#include <sound/control.h>
#include <sound/core.h>
#include <sound/tlv.h>
#include "ctatc.h"
#include "ct_compat.h"
#include "cthw20k2.h"
#include "ct_w2fx.h"
#include "ct_wm20k2.h"
#include "ct_svm.h"
#include "ct_micmon.h"
#include "ct_spdif.h"
#include "ct_winmode.h"	/* ct_legacy_controls, ct_fw_ctl_hidden (shared with the 20K1) */

#define OP_WRITE	1
#define OP_TASK		10		/* controls only: a DSP task's entry address (voice effects, CMSS-3D Type) */
#define FX_RAW_MAX	64
#define FX_TASK_ADD	3
#define FX_TASK_REMOVE	5
#define FX_TASK_SWAP	0xA		/* list B: arg = new PC << 16 | old PC */
#define FX_MAX_CTL	64
#define FX_SLIDER	0x80000000
#define FX_RESTORE	0x80000000
#define FX_MAX_STATES	512
#define FX_MAX_ENUM	64

/* 20K2 addresses (20K1 - 0x10000) */
#define FX_PARAM_LO	0x140000	/* parameter engine: current 0x140000.., target 0x144000.., slope 0x148000.. */
#define FX_PARAM_HI	0x14C000
#define FX_PSLOPE_LO	0x148000
#define FX_COEF_LO	0x188000	/* filter coefficients (Bass Boost sections) */
#define FX_COEF_HI	0x18C000
#define FX_PT_LO	0x144000	/* parameter targets; slope = target + 0x4000, current value = target - 0x4000 */
#define FX_PT_HI	0x148000
#define FX_FMEM		0x138000	/* the filters' memory words (20K1 0x148000) */
#define FX_NPARAMS	4096

#define FX_MASTER	"DSP Master Playback Volume"
#define FX_BASS_SWITCH	"DSP Bass Boost Playback Switch"
#define FX_BASS_LEVEL	"DSP Bass Boost Level Playback Volume"
#define FX_EAX_SWITCH	"DSP EAX Playback Switch"
#define FX_EAX_LEVEL	"DSP EAX Level Playback Volume"
#define FX_EAX_PRESET	"DSP EAX Preset"
#define FX_EAX_MOD	"DSP EAX Mod "
/* EAX in the recording (ct_winmode.c, 2026-11-23; here 2026-11-30): one reverb serves the speakers and the recording, so the
 * driver decides what feeds it (the voice) and whether it is heard (eax_route) */
#define FX_EAX_AUDIO	"DSP EAX Audio Playback Switch"
#define FX_EAX_MIC	"DSP EAX Mic Playback Switch"
#define FX_EAX_REC	"DSP EAX Recording Playback Switch"
#define FX_EAX_REC_LEVEL "DSP EAX Recording Level Playback Volume"
#define FX_EAX_OFF	0xa8		/* 1e-5, what Windows' EAX off fades to */
#define FX_REC_SOURCE	"DSP Recording Source"	/* states 'Mic' / 'What U Hear': rewires the writer's inputs */
#define FX_MIC_VOLUME	"DSP Mic Capture Volume"
#define FX_MONITOR	"DSP Mic Monitor Playback Switch"
#define FX_VOICE	"DSP Voice Effect"
#define FX_VOICE_PRE	"DSP Voice "
#define FX_VOICE_MON	"DSP Voice Monitor Playback Switch"
#define FX_VOICE_REC	"DSP Voice Recording Playback Switch"
#define FX_VOICE_LEVEL	"DSP Voice Level Playback Volume"
#define FX_VOICE_ROUTE	"DSP Voice Route "	/* hidden: off/on (or level) writes the driver uses */
#define FX_SPK		"DSP CMSS-3D Type"
#define FX_CMSS		"DSP CMSS-3D Playback Switch"
#define FX_STEP_MS	100		/* Bass Boost level: one recorded pass per step, as Windows */
#define FX_BASS_FADE_MS	100
#define FX_BASS_HOLD_MS	60

/* NOT registered (all others are): the driver's own route writes (the EAX switches are registered since 2026-11-30) */
static const char *const fx_hidden[] = {
	"DSP Route Input",
};

struct fx_state {
	char label[16];
	u32 n;
	u32 *ops;			/* n pairs (w0, w1) */
};

struct fx_ctl {
	char name[44];
	u32 n_states;
	struct fx_state *st;
	unsigned int want, def, at;
	bool slider, boolean, registered;
	struct snd_kcontrol *kctl;	/* once registered */
	bool raw;			/* RAW: slider flag + 1 state - one value per target register of st[0] (hidden, CARD) */
	bool raw_set;			/* values given since the last preset: written again after a load */
	u32 *raw_val;
};

static struct {
	struct ct_atc *atc;
	struct mutex lock;		/* the table, want/at and every register write from here */
	struct fx_ctl c[FX_MAX_CTL];
	unsigned int n;
	bool live;			/* a DSP load finished and nothing stopped it since */
	bool gone;			/* ct_w2fx_free(): controls may outlive the data, they only read 'want' then */
	bool mismatch;			/* a later firmware's controls differ from the registered ones: not used */
} fx;

static DECLARE_BITMAP(fx_fades, FX_NPARAMS);

/* the master's 101 states are -50 .. 0 dB in 0.5 dB steps (labels): a dB scale, so PipeWire's volume is the DSP's master
 * (profile path xfi-dsp-output.conf, element "DSP Master") - as ct_winplay.c's control on the 20K1 */
static const DECLARE_TLV_DB_SCALE(fx_master_tlv, -5000, 50, 1);

static void wr(u32 reg, u32 val) { ct20k2_reg_write(fx.atc->hw, reg, val); }
static u32 rd(u32 reg) { return ct20k2_reg_read(fx.atc->hw, reg); }

/* voice effects / CMSS-3D Type state (what the DSP has) - reset at every load. A voice state may run several tasks (2026-12-02,
 * voice chain test: effects in a row, or extra load): added in the state's order, removed in reverse. */
#define FX_VOICE_TASKS	9
static u32 voice_at, spk_at;
static u32 voice_task[FX_VOICE_TASKS], voice_n;	/* the tasks of the voice state that runs now */
/*
 * The voice CHAIN (2026-12-02, analysis/voice_chain/: chain_recipe.py, RESEARCH.md, card test hpvt): up to 4 voice effects in a
 * row. Position 1 reads the mic, each later one the previous one's output (two spare data words), the last writes where the
 * single effect does. The recipe links every effect per position ("DSP Voice Route Mid 1..3" = feeding the next, "End 2..4" =
 * the last; a chain of one = FX_VOICE's states); a position's data sit at position 1's areas + fx_chain_delta (the settings
 * controls' writes are moved there, chain_addr). Effects as FX_VOICE's states; chain_at[0] = voice_at.
 */
#define FX_CHAIN_MAX	4
#define FX_VOICE_CHAIN	"DSP Voice Chain"
static const int fx_chain_delta[FX_CHAIN_MAX] = { 0, 0x40, -0x40, -0x7C };	/* chain_recipe.py DELTA */
static unsigned int chain_at[FX_CHAIN_MAX];	/* the effects running now (0 = end of the chain) */
static unsigned int chain_want[FX_CHAIN_MAX];	/* "DSP Voice Chain" (chain_want[0] = FX_VOICE's want) */
static bool chain_ok;				/* this firmware has the six position variants (chain_check, every load) */
static bool voice_ok = true;			/* the tasks running are the ones listed for chain_at (voice_set) */
static struct snd_kcontrol *fx_chain_kctl;	/* "DSP Voice Chain", once registered */
static int voice_rt[5];
enum { VR_INPUT, VR_DRY, VR_FEED, VR_REC, VR_MON };
static unsigned int fx_mic_boost = 20;	/* dB: hw_adc_input_select's mic gain, which the load leaves */
static bool fx_mic_ok, fx_front_on;	/* the front-mic block below */
static void front_gain(void);
static bool fx_line_at;			/* Line-In applied (the block after the front mic): recorder on the rear ADC, mic off */
static void line_taps(void);
static bool fx_line_want, fx_line_added;
static struct snd_kcontrol *fx_line_kctl;
static int line_request(bool on);	/* fx.lock held */
static bool fx_spdif_at, fx_spdif_added, fx_spdif_tx_at;
static struct ct_spdif_layout fx_spdif;
static u32 fx_spdif_tx_saved[3], fx_spdif_rx_saved[2];
static struct snd_kcontrol *fx_spdif_kctl;
static void spdif_taps(void);
static void spdif_rx_stop(bool restore_rec);
static int spdif_request(bool on);
/* S/PDIF was the source when the PC went to sleep: still the one shown, and put back once the DSP runs again
 * (ct_w2fx_stream_started), as Line-In is. Until then the capture is silent, not the mic (ct_w2fx_rec_hold) - and it stays so
 * when S/PDIF can't be started: the desktop's port still says S/PDIF In, the mic must not be recorded under that name (Codex
 * review 2026-12-23 A2). Picking a source ends it; S/PDIF picked again tries again. */
static bool fx_spdif_resume;

static bool spdif_selected(void)
{
	return fx_spdif_at || fx_spdif_resume;
}

static void spdif_notify(void)
{
	if (fx_spdif_kctl)
		snd_ctl_notify(fx.atc->card, SNDRV_CTL_EVENT_MASK_VALUE, &fx_spdif_kctl->id);
}

static bool is_param(u32 a) { return a >= FX_PARAM_LO && a < FX_PARAM_HI; }
static u32 op_addr(const u32 *ops, u32 k) { return ops[2 * k] & 0x0FFFFFFF; }
static bool op_write(const u32 *ops, u32 k) { return (ops[2 * k] >> 28) == OP_WRITE; }

static struct fx_ctl *find(const char *name)
{
	for (unsigned int i = 0; i < fx.n; i++)
		if (!strcmp(fx.c[i].name, name))
			return &fx.c[i];
	return NULL;
}

static bool on(const char *name)
{
	const struct fx_ctl *c = find(name);

	return c && c->want;
}

/* recording the mic (not What U Hear): ct_w2rec.c's mono copy reads this one scalar (ct_w2fx_rec_mono, below) */
static bool fx_rec_mic = true;			/* the start state: 'Mic' */

static void rec_mic_publish(void)		/* under fx.lock */
{
	WRITE_ONCE(fx_rec_mic, !on(FX_REC_SOURCE) && !fx_line_at && !fx_spdif_at);	/* state 0 = 'Mic' (no such control: the mic); Line-In: stereo */
}

static bool wanted(const char *name)
{
	if (!strncmp(name, FX_VOICE_ROUTE, strlen(FX_VOICE_ROUTE)))
		return false;
	for (unsigned int i = 0; i < ARRAY_SIZE(fx_hidden); i++)
		if (!strcmp(fx_hidden[i], name))
			return false;
	return true;
}

static void state_write(const struct fx_ctl *c, u32 s)
{
	const struct fx_state *st = &c->st[s];

	for (u32 k = 0; k < st->n; k++)
		if (op_write(st->ops, k))
			wr(op_addr(st->ops, k), st->ops[2 * k + 1]);
}

/* ---- SVM Strength (ct_svm.h, as ct_winmode.c wm_svm_*) ------------------------------------------------------------ */
static u32 svm_pg;				/* the loaded firmware's postGain address, 0: its SVM is not the measured one */
static unsigned int svm_want = CT_SVM_STRENGTH_DEF;
static bool svm_scout;				/* Scout Mode: strength 150 + the fast release (ct_svm.h) */

static void svm_check(const struct fx_ctl *c)	/* at every load */
{
	svm_pg = c && c->n_states == 2 && !strcmp(c->st[1].label, "on") ? ct_svm_fit(c->st[1].ops, c->st[1].n) : 0;
}

static void svm_strength_write(void)		/* under fx.lock, SVM on: release and slope first, the make-up gain last */
{
	u32 pg, sl, rl;

	ct_svm_state(READ_ONCE(svm_want), READ_ONCE(svm_scout), &pg, &sl, &rl);
	wr(svm_pg + CT_SVM_RELEASE_OFF, rl);
	wr(svm_pg + CT_SVM_SLOPE_OFF, sl);
	wr(svm_pg, pg);
}

/* the switch: Creative's states, 'on' with the strength's (or Scout's) release and slope first (gainOrUnity is still 0) and
 * make-up gain in place of the state's last write (its second write, postGain muted while the filters change, stays); 'off'
 * puts Creative's release back */
static void svm_apply(const struct fx_ctl *c)
{
	const struct fx_state *st = &c->st[c->want];
	u32 pg, sl, rl;

	if (!c->want || !svm_pg) {
		state_write(c, c->want);
		if (svm_pg) {
			ct_svm_state(0, false, &pg, &sl, &rl);
			wr(svm_pg + CT_SVM_RELEASE_OFF, rl);
		}
		return;
	}
	ct_svm_state(READ_ONCE(svm_want), READ_ONCE(svm_scout), &pg, &sl, &rl);
	wr(svm_pg + CT_SVM_RELEASE_OFF, rl);
	wr(svm_pg + CT_SVM_SLOPE_OFF, sl);
	for (u32 k = 0; k < st->n; k++)
		if (op_write(st->ops, k))
			wr(op_addr(st->ops, k), k == st->n - 1 ? pg : st->ops[2 * k + 1]);
}

/* ---- Mic Monitor level (ct_micmon.h, as ct_winmode.c wm_mm_*) ------------------------------------------------------ */
static struct ct_micmon mm_map;			/* the loaded firmware's monitor params */
static bool mm_fit;				/* its Mic Monitor is the known one: the level works */
static unsigned int mm_want = CT_MICMON_ZERO;
static u32 mm_at;				/* the target last written (8.24), 0 = off */

static void mm_check(const struct fx_ctl *c)	/* at every load (the load leaves the monitor off) */
{
	mm_fit = c && c->n_states == 2 && !strcmp(c->st[1].label, "on") && ct_micmon_fit(c->st[1].ops, c->st[1].n, &mm_map);
	mm_at = 0;
}

/* the switch: Creative's states at 0 dB; 'on' at another level = Creative's start (0) ramping to that level */
static void mm_apply(const struct fx_ctl *c)
{
	u32 g = ct_micmon_gain(READ_ONCE(mm_want));

	if (!mm_fit || !c->want || g == ct_micmon_gain(CT_MICMON_ZERO)) {
		state_write(c, c->want);
		mm_at = c->want ? ct_micmon_gain(CT_MICMON_ZERO) : 0;
		return;
	}
	for (int ch = 0; ch < 2; ch++) {
		wr(mm_map.tgt[ch], 0);
		wr(mm_map.step[ch], 0);
		wr(mm_map.cur[ch], 0);
		wr(mm_map.tgt[ch], g);
		wr(mm_map.step[ch], ct_micmon_on_step(g));
	}
	mm_at = g;
}

static void mm_level_write(void)		/* under fx.lock, monitor on: Windows' slider step (freeze, then ramp) */
{
	u32 g = ct_micmon_gain(READ_ONCE(mm_want));

	if (g == mm_at)
		return;
	for (int ch = 0; ch < 2; ch++) {
		wr(mm_map.tgt[ch], mm_at);
		wr(mm_map.step[ch], 0);
		wr(mm_map.cur[ch], mm_at);
		wr(mm_map.tgt[ch], g);
		wr(mm_map.step[ch], ct_micmon_step(mm_at, g));
	}
	mm_at = g;
}

/* ---- Bass Boost (ct_winmode.c: wm_bass_write / wm_bass_switch_write / wm_bass_step) ------------------------------ */
/*
 * Computed (2026-11-30, ct_winmode.c's formula, analysis/bassboost/model.py): each of the level's 14 sections is one biquad,
 * the bilinear transform at 96 or 192 kHz of H(s) = s (s + k wp) / (s + wp)^2, wp = 2 pi r fc; k and r depend only on the
 * level, the cutoff fc only scales frequency. Words (8.24) at section + 0/4/8/0x10/0x14: b1, b2, a1, a2, b0 over a0. Used
 * only when the firmware's level states match the formula at 100 Hz (bass_check, every load): then 'DSP Bass Boost
 * Cutoff' (10..200 Hz) works and every level step is computed at the cutoff.
 */
#define FX_BASS_LEVELS	19
#define FX_BASS_FC_MIN	10
#define FX_BASS_FC_MAX	200
#define FX_BASS_FC_DEF	100		/* Windows' default, where 'on' leaves the card */
static const u64 bass_pi_fs_tab[] = { 9211247073ULL, 4605623536ULL };	/* pi / fs in Q48, 96 / 192 kHz */
static u64 bass_pi_fs = 9211247073ULL;
static const u64 bass_k[FX_BASS_LEVELS] = {
	10702743077ULL, 11482530041ULL, 12311616542ULL, 13192514211ULL, 14127817003ULL, 15120200534ULL, 16172421111ULL,
	17287314445ULL, 18467794015ULL, 19716849081ULL, 21037542316ULL, 22433007054ULL, 23906444118ULL, 25461118236ULL,
	27100354012ULL, 28827531445ULL, 30646080992ULL, 32559478143ULL, 34571237526ULL };
static const u64 bass_r[FX_BASS_LEVELS] = {
	3511585619ULL, 3575259959ULL, 3636572002ULL, 3695521749ULL, 3752109200ULL, 3806334354ULL, 3858197211ULL,
	3907697772ULL, 3954836037ULL, 3999612005ULL, 4042025677ULL, 4082077052ULL, 4119766131ULL, 4155092914ULL,
	4188057400ULL, 4218659589ULL, 4246899482ULL, 4272777079ULL, 4296292379ULL };
static bool bass_calc;			/* this firmware's level states match: computed, the cutoff works */
static unsigned int bass_fc_want = FX_BASS_FC_DEF, bass_fc_at = FX_BASS_FC_DEF;

static s32 bass_div(s64 n, u64 a0)		/* round(n / a0) in 8.24 */
{
	u64 v = (mul_u64_u64_div_u64(n < 0 ? -(u64)n : (u64)n, 1ULL << 25, a0) + 1) >> 1;

	return n < 0 ? -(s32)v : (s32)v;
}

static void bass_words(unsigned int lvl, unsigned int fc, s32 w[5])
{
	const u64 one = 1ULL << 48;
	u64 x = mul_u64_u64_shr(bass_r[lvl] * fc, bass_pi_fs, 32);	/* wp / (2 fs), Q48 */
	u64 x2 = mul_u64_u64_shr(x, x, 48);
	u64 kx = mul_u64_u64_shr(bass_k[lvl], x, 32);
	u64 a0 = one + 2 * x + x2;
	s64 n[5] = { -2 * (s64)one, (s64)one - (s64)kx, 2 * (s64)x2 - 2 * (s64)one, (s64)(one - 2 * x + x2),
		     (s64)(one + kx) };

	for (int i = 0; i < 5; i++)
		w[i] = bass_div(n[i], a0);
}

static int bass_word(u32 a)		/* which word of a section an address is, -1: none */
{
	if (a < FX_COEF_LO || a >= FX_COEF_HI)
		return -1;
	switch (a & 0x1F) {
	case 0x00: return 0;
	case 0x04: return 1;
	case 0x08: return 2;
	case 0x10: return 3;
	case 0x14: return 4;
	}
	return -1;
}

/* the formula against the level states at 100 Hz: most section words within 16 LSB (Windows' passes overlap a little) */
static bool bass_fits(const struct fx_ctl *c)
{
	for (u32 s = 0; s < c->n_states; s++) {
		const struct fx_state *st = &c->st[s];
		u32 good = 0, all = 0;
		s32 w[5];

		bass_words(s, FX_BASS_FC_DEF, w);
		for (u32 k = 0; k < st->n; k++) {
			int i = op_write(st->ops, k) ? bass_word(op_addr(st->ops, k)) : -1;

			if (i < 0)
				continue;
			all++;
			good += abs((s32)st->ops[2 * k + 1] - w[i]) <= 16;
		}
		if (all < 5 || good * 3 < all * 2)
			return false;
	}
	return true;
}

static void bass_check(const struct fx_ctl *c)	/* at every load: which rate fits, if any */
{
	bass_calc = false;
	bass_pi_fs = bass_pi_fs_tab[0];
	if (!c || !c->st || !c->slider || c->n_states != FX_BASS_LEVELS)
		return;
	for (u32 i = 0; i < ARRAY_SIZE(bass_pi_fs_tab); i++) {
		bass_pi_fs = bass_pi_fs_tab[i];
		if (bass_fits(c)) {
			bass_calc = true;
			return;
		}
	}
	bass_pi_fs = bass_pi_fs_tab[0];
}

/* the coefficients of state 'at' at cutoff bass_fc_at (computed if bass_calc), not the filters' memory words */
static void bass_level_write(const struct fx_ctl *l)
{
	const struct fx_state *st = &l->st[l->at];
	bool calc = bass_calc && l->at < FX_BASS_LEVELS;
	s32 w[5];

	if (calc)
		bass_words(l->at, bass_fc_at, w);
	for (u32 k = 0; k < st->n; k++) {
		u32 a = op_addr(st->ops, k);
		int i = calc ? bass_word(a) : -1;

		if (op_write(st->ops, k) && a >= FX_COEF_LO && a < FX_COEF_HI)
			wr(a, i < 0 ? st->ops[2 * k + 1] : (u32)w[i]);
	}
}

static void bass_fn(struct work_struct *w);
static DECLARE_DELAYED_WORK(bass_work, bass_fn);

/* under fx.lock: one step towards the wanted level (one state) and cutoff (x1.2 / x0.8, as Windows ramps a drag);
 * true = more to go. Off: both wait for 'on' */
static bool bass_step_once(struct fx_ctl *l)
{
	unsigned int fc = bass_calc ? READ_ONCE(bass_fc_want) : bass_fc_at, at = bass_fc_at;

	if (!on(FX_BASS_SWITCH) || (l->at == l->want && at == fc))
		return false;
	if (l->at != l->want)
		l->at += l->at < l->want ? 1 : -1;
	if (at < fc)
		bass_fc_at = min(at * 6 / 5, fc);
	else if (at > fc)
		bass_fc_at = max(at * 4 / 5, fc);
	bass_level_write(l);
	return l->at != l->want || bass_fc_at != fc;
}

static void bass_fn(struct work_struct *w)
{
	struct fx_ctl *l;
	bool more = false;

	mutex_lock(&fx.lock);
	l = fx.gone ? NULL : find(FX_BASS_LEVEL);
	if (l && fx.live)
		more = bass_step_once(l);
	mutex_unlock(&fx.lock);
	if (more)
		schedule_delayed_work(&bass_work, msecs_to_jiffies(FX_STEP_MS));
}

static void bass_switch_write(struct fx_ctl *sw, struct fx_ctl *l)
{
	const struct fx_state *st = &sw->st[sw->want];
	u32 last = st->n;			/* first write of the last run of parameter writes */

	for (u32 k = st->n; k-- > 0;) {
		if (!op_write(st->ops, k))
			continue;
		if (is_param(op_addr(st->ops, k)))
			last = k;
		else if (last != st->n)
			break;
	}
	/* before the pause only the fades (a parameter whose last slope is not 0), the jumps (slope 0) after it, while silent */
	bitmap_zero(fx_fades, FX_NPARAMS);
	for (u32 k = 0; k < last; k++) {
		u32 a = op_addr(st->ops, k);

		if (op_write(st->ops, k) && a >= FX_PSLOPE_LO && a < FX_PARAM_HI)
			assign_bit(((a - FX_PARAM_LO) & 0x3FFF) >> 2, fx_fades, st->ops[2 * k + 1] != 0);
	}
	for (int pass = 0; pass < 2; pass++) {
		for (u32 k = 0; k < last; k++) {
			u32 a = op_addr(st->ops, k);

			if (op_write(st->ops, k) && is_param(a) &&
			    test_bit(((a - FX_PARAM_LO) & 0x3FFF) >> 2, fx_fades) == !pass)
				wr(a, st->ops[2 * k + 1]);
		}
		if (!pass)
			msleep(FX_BASS_FADE_MS);
	}
	for (u32 k = 0; k < st->n; k++) {	/* ALL the coefficients (most come after the last parameter run in 'on'),
						 * never the filters' memory words (0x138000..: a pop) */
		u32 a = op_addr(st->ops, k);

		if (op_write(st->ops, k) && a >= FX_COEF_LO && a < FX_COEF_HI)
			wr(a, st->ops[2 * k + 1]);
	}
	if (l) {
		if (sw->want) {
			l->at = l->want;	/* 'on': straight to the wanted level and cutoff, while silent */
			if (bass_calc)
				bass_fc_at = READ_ONCE(bass_fc_want);
			bass_level_write(l);
		} else {
			l->at = l->def;		/* 'off' = pass-through; the next 'on' sets level and cutoff */
			bass_fc_at = FX_BASS_FC_DEF;
		}
	}
	msleep(FX_BASS_HOLD_MS);
	for (u32 k = last; k < st->n; k++)
		if (op_write(st->ops, k) && is_param(op_addr(st->ops, k)))
			wr(op_addr(st->ops, k), st->ops[2 * k + 1]);
}

/* ---- apply -------------------------------------------------------------------------------------------------------- */
static void eax_sync(const struct fx_ctl *p)	/* an EAX preset: the Mod sliders to the preset's values */
{
	const struct fx_state *ps = &p->st[p->want];

	for (unsigned int i = 0; i < fx.n; i++) {
		struct fx_ctl *c = &fx.c[i];
		u32 reg, v = 0, best = 0, bd = U32_MAX;
		bool found = false;

		if (!c->slider || strncmp(c->name, FX_EAX_MOD, strlen(FX_EAX_MOD)) || !c->st[0].n)
			continue;
		reg = op_addr(c->st[0].ops, 0);
		for (u32 k = 0; k < ps->n; k++)
			if (op_write(ps->ops, k) && op_addr(ps->ops, k) == reg) {
				v = ps->ops[2 * k + 1];
				found = true;
			}
		for (u32 k = 0; found && k < c->n_states; k++) {
			u32 x = c->st[k].n ? c->st[k].ops[1] : 0, d = x > v ? x - v : v - x;

			if (d < bd) {
				bd = d;
				best = k;
			}
		}
		if (found)
			c->want = c->at = best;
	}
}

/* ---- RAW controls, voice effects, CMSS-3D Type (ct_winmode.c wm_raw_apply / wm_voice_* / wm_spk_apply, 20K2 addresses) ---- */
/* a RAW control's words: parameter targets, delay words (filter coefficients, their 2 memory words cleared with them as
 * Creative's code does), the cores' general memory (XGP/YGP, never a core's control registers) */
static bool raw_addr_ok(u32 a)
{
	return !(a & 3) && ((a >= FX_PT_LO && a < FX_PT_HI) || (a >= FX_COEF_LO && a < FX_COEF_HI) ||
			    (a >= 0x100000 && a < 0x108000 && (a & 0x1FFF) >= 0x1000));
}

static u32 voice_pc(const struct fx_ctl *c, u32 state)	/* the state's first task entry (0 = none): CMSS-3D Type */
{
	for (u32 k = 0; k < c->st[state].n; k++)
		if ((c->st[state].ops[2 * k] >> 28) == OP_TASK)
			return c->st[state].ops[2 * k] & 0x0FFFFFFF;
	return 0;
}

/* the state's task entries in order (at most FX_VOICE_TASKS; a state with more is refused: 0) */
static u32 voice_pcs(const struct fx_ctl *c, u32 state, u32 *pc)
{
	u32 n = 0;

	for (u32 k = 0; k < c->st[state].n; k++)
		if ((c->st[state].ops[2 * k] >> 28) == OP_TASK) {
			if (n == FX_VOICE_TASKS)
				return 0;
			pc[n++] = c->st[state].ops[2 * k] & 0x0FFFFFFF;
		}
	return n;
}

/* a setting of the voice effect that is loaded now ("DSP Voice <label> ...") */
/* the chain position (0..3) of the running effect whose setting c is ("DSP Voice <label> ..."); -1: none of them */
static int voice_place(const struct fx_ctl *c)
{
	const struct fx_ctl *v = find(FX_VOICE);
	size_t n = strlen(FX_VOICE_PRE), l;

	if (!v || strncmp(c->name, FX_VOICE_PRE, n))
		return -1;
	for (int k = 0; k < FX_CHAIN_MAX; k++) {
		unsigned int e = chain_at[k];

		if (!e || e >= v->n_states)
			break;
		l = strlen(v->st[e].label);
		if (!strncmp(c->name + n, v->st[e].label, l) && (c->name[n + l] == ' ' || !c->name[n + l]))
			return k;
	}
	return -1;
}

static bool voice_setting(const struct fx_ctl *c)
{
	return voice_place(c) >= 0;
}

/* a setting's address at chain position k: position 1's data areas (chain_recipe.py FOOT: XGP 0x540+25, YGP 0x740+14,
 * inparms 0x760+15) moved by the position's offset; anything else (delay-line taps, outparms, code) stays */
static u32 chain_addr(u32 a, int k)
{
	u32 i;

	if (k <= 0 || k >= FX_CHAIN_MAX || a < 0x100000 || a >= 0x102000)
		return a;
	i = (a - 0x100000) / 4;
	if ((i >= 0x540 && i < 0x559) || (i >= 0x740 && i < 0x74E) || (i >= 0x760 && i < 0x76F))
		return a + 4 * fx_chain_delta[k];
	return a;
}

/* a voice setting control's state at its effect's chain position */
static void voice_setting_write(const struct fx_ctl *c, int k)
{
	const struct fx_state *st = &c->st[c->want];

	for (u32 j = 0; j < st->n; j++)
		if (op_write(st->ops, j))
			wr(chain_addr(op_addr(st->ops, j), k), st->ops[2 * j + 1]);
}

static void raw_apply(const struct fx_ctl *c)
{
	int k = 0;

	if (!strncmp(c->name, FX_VOICE_PRE, strlen(FX_VOICE_PRE))) {
		k = voice_place(c);
		if (k < 0)
			return;			/* a voice effect's settings: kept, written when it is loaded */
	}
	for (u32 j = 0; j < c->st[0].n; j++) {
		u32 a = chain_addr(op_addr(c->st[0].ops, j), k);	/* (its chain position's data) */

		if (a >= FX_COEF_LO && a < FX_COEF_HI) {
			u32 mem = FX_FMEM + ((a >> 12) & 3) * 0x2000 + 2 * (a & 0xFFF);

			wr(a, c->raw_val[j]);
			wr(mem, 0);
			wr(mem + 4, 0);
		} else if (a >= FX_PT_LO && a < FX_PT_HI) {
			wr(a, c->raw_val[j]);		/* target */
			wr(a + 0x4000, 0);		/* slope: none, a jump */
			wr(a - 0x4000, c->raw_val[j]);	/* current value */
		} else {
			wr(a, c->raw_val[j]);
		}
	}
}

/* ---- EAX in the recording (ct_winmode.c wm_eax_rec_write / wm_eax_route) ------------------------------------------ */
static bool voice_fed;			/* the reverb gets the voice effect's output, not the plain voice */
static int eax_feed_at, eax_hear_at;	/* what the card has: voice into the reverb, reverb on the speakers */

/* the reverb's level in the recording: it follows the mic's recording level, which the voice goes through but the reverb
 * does not (a voice effect takes its input after that level already) */
static void eax_rec_write(void)
{
	const struct fx_ctl *l = find(FX_EAX_REC_LEVEL), *mv = find(FX_MIC_VOLUME);
	u32 a, v = FX_EAX_OFF, now, d;

	if (!l || !l->st || !l->st[l->want].n)
		return;
	a = op_addr(l->st[l->want].ops, 0);
	if (a < FX_PT_LO || a >= FX_PT_HI)
		return;
	if (on(FX_EAX_SWITCH) && on(FX_EAX_REC)) {
		v = l->st[l->want].ops[1];
		if (mv && mv->st && !voice_fed && mv->st[mv->want].n && mv->st[mv->n_states - 1].n &&
		    mv->st[mv->n_states - 1].ops[1])
			v = (u32)div_u64((u64)v * mv->st[mv->want].ops[1], mv->st[mv->n_states - 1].ops[1]);
		v = max_t(u32, v, FX_EAX_OFF);
	}
	now = rd(a - 0x4000);				/* the current value: glide from there */
	d = v > now ? v - now : now - v;
	if (!d)
		return;
	wr(a, v);
	wr(a + 0x4000, clamp_t(u32, (u32)(((u64)d * 0x1892) >> 24), 1, 0x7fff) | (v < now ? 0x8000 : 0));
}

static bool fx_capturing;		/* the DSP capture (device 7) runs: something records (ct_w2fx_capture) */

/*
 * who feeds the reverb with the voice, and whether it is heard: the recording alone is not a reason to hear it. 'Apply to
 * recording' feeds it only while the mic is actually recorded (2026-11-30, user: with 'Apply to PC audio' on, tapping the
 * mic gave its echo on the speakers although nothing recorded - one reverb serves both): capture running, source Mic
 */
static void eax_route(void)
{
	const struct fx_ctl *sw = find(FX_EAX_SWITCH), *lvl = find(FX_EAX_LEVEL), *mic = find(FX_EAX_MIC);
	bool mon = on(FX_EAX_MIC) && on(FX_MONITOR);
	bool rec = on(FX_EAX_REC) && READ_ONCE(fx_capturing) && !on(FX_REC_SOURCE) && !fx_line_at && !fx_spdif_at;	/* source state 0 = Mic */
	int feed = mon || rec;
	int hear = on(FX_EAX_SWITCH) && (mon || on(FX_EAX_AUDIO));

	if (mic && feed != eax_feed_at && (u32)feed < mic->n_states) {
		state_write(mic, feed);
		eax_feed_at = feed;
	}
	if (sw && lvl && hear != eax_hear_at) {
		if (hear)
			state_write(lvl, lvl->want);
		else
			state_write(sw, 0);
		eax_hear_at = hear;
	}
	eax_rec_write();
}

static void capture_fn(struct work_struct *w)
{
	mutex_lock(&fx.lock);
	if (!fx.gone && fx.live && find(FX_EAX_REC))
		eax_route();
	mutex_unlock(&fx.lock);
}
static DECLARE_WORK(capture_work, capture_fn);

/* ct_w2rec.c: the capture started / stopped (atomic context ok) - the voice into the reverb only while it runs */
void ct_w2fx_capture(bool on)
{
	if (!READ_ONCE(fx.atc) || READ_ONCE(fx_capturing) == on)
		return;
	WRITE_ONCE(fx_capturing, on);
	schedule_work(&capture_work);
}

/*
 * The voice effect's return to the headphones (Mic Monitor): the Voice tab's Level x the Mic Monitor level (2026-12-02, user: with
 * an effect on Mic Monitor the Mic Monitor Level slider did nothing - the plain monitor it scales is off then). The route level's
 * states jump the returns' params (target and current: scaled; the slope words as they are). Under fx.lock.
 */
static void voice_mon_level(void)
{
	const struct fx_ctl *l = find(FX_VOICE_LEVEL), *r = find(FX_VOICE_ROUTE "Level");
	const u32 one = ct_micmon_gain(CT_MICMON_ZERO);
	u32 g = mm_fit ? ct_micmon_gain(READ_ONCE(mm_want)) : one;
	const struct fx_state *st;

	if (!l || !r || l->want >= r->n_states || voice_rt[VR_MON] != 1)
		return;
	st = &r->st[l->want];
	for (u32 k = 0; k < st->n; k++) {
		u32 a = op_addr(st->ops, k), v = st->ops[2 * k + 1];

		if (!op_write(st->ops, k))
			continue;
		if (g != one && ((a >= FX_PT_LO && a < FX_PT_HI) || (a >= FX_PT_LO - 0x4000 && a < FX_PT_HI - 0x4000)))
			v = (u32)div_u64((u64)v * g, one);
		wr(a, v);
	}
}

static void voice_level(void)
{
	const struct fx_ctl *l = find(FX_VOICE_LEVEL);

	if (l && voice_rt[VR_REC] == 1)		/* else the recording's share stays down */
		state_write(l, l->want);
	voice_mon_level();
}

/* the mic into the effect, its output to the headphones instead of the plain monitor, to the reverb and to the recording */
static void voice_route(void)
{
	static const char * const name[] = { FX_VOICE_ROUTE "Input", FX_VOICE_ROUTE "Dry", FX_VOICE_ROUTE "Feed",
					     FX_VOICE_ROUTE "Recording", FX_VOICE_ROUTE "Monitor" };
	bool act = voice_at && voice_n;
	bool mon = act && on(FX_VOICE_MON) && on(FX_MONITOR);
	bool rec = act && on(FX_VOICE_REC);
	int want[5] = { act, !mon, mon || rec, rec, mon };
	bool level = false;

	for (int i = 0; i < 5; i++) {
		const struct fx_ctl *c = find(name[i]);

		if (!c || voice_rt[i] == want[i] || (u32)want[i] >= c->n_states)
			continue;
		state_write(c, want[i]);
		voice_rt[i] = want[i];
		level |= i >= VR_REC;
	}
	if (level)
		voice_level();
	if (voice_fed != (mon || rec)) {		/* the reverb's recording level depends on it */
		voice_fed = mon || rec;
		eax_rec_write();
	}
}

static unsigned int chain_len(const unsigned int *e)
{
	unsigned int n = 0;

	while (n < FX_CHAIN_MAX && e[n])
		n++;
	return n;
}

/*
 * Under fx.lock: the chain e[0..n-1] of FX_VOICE's states (n = 0: no effect = its 'Off', Creative's Chorus task; n = 1: its own
 * states). The returns silent, the running tasks out (last added first), every position's code and data written (nothing runs
 * there now), each effect's settings at its position, the tasks in (in chain order: the first effect runs first), the routes.
 * 0, or an error (Codex rechecks 6BB1BEFD #1 and 8CF6887C #1, 2026-12-02): a task command without its answer may have been
 * carried out or not - the DSP's list is not readable - so ANY failed command makes the state unknown: every listed task is
 * tried out (voice_drop: one failure doesn't stop the others; what doesn't come out stays listed, an ADD without answer is
 * listed too, as maybe running), NO effect routed (the plain voice), chain_want and FX_VOICE's want = none, voice_ok false (no
 * 'this chain runs' shortcut: the same request tries again, the next change takes the leftovers out first; a reload of the
 * mode clears it all); -EIO
 */
/* every listed task out, last added first; the ones whose removal fails stay listed, in order. Returns how many stayed */
static unsigned int voice_drop(void)
{
	u32 kept[FX_VOICE_TASKS];
	unsigned int n = 0;

	for (unsigned int i = voice_n; i-- > 0; )
		if (ct_wm20k2_task(voice_task[i], FX_TASK_REMOVE))
			kept[n++] = voice_task[i];
	for (unsigned int i = 0; i < n; i++)
		voice_task[i] = kept[n - 1 - i];
	voice_n = n;
	return n;
}

static int voice_set(const unsigned int *e, unsigned int n)
{
	static const char * const var[2][FX_CHAIN_MAX] = {	/* [last][position] */
		{ FX_VOICE_ROUTE "Mid 1", FX_VOICE_ROUTE "Mid 2", FX_VOICE_ROUTE "Mid 3", NULL },
		{ NULL, FX_VOICE_ROUTE "End 2", FX_VOICE_ROUTE "End 3", FX_VOICE_ROUTE "End 4" } };
	struct fx_ctl *v = find(FX_VOICE);
	const struct fx_ctl *off = find(FX_VOICE_ROUTE "Monitor"), *pos[FX_CHAIN_MAX];
	unsigned int st[FX_CHAIN_MAX], np = 0, k;
	u32 pc[FX_VOICE_TASKS];

	if (!v || n > FX_CHAIN_MAX || (n > 1 && !chain_ok))
		return -EINVAL;
	if (voice_ok && voice_n && chain_len(chain_at) == n && !memcmp(chain_at, e, n * sizeof(*e)))
		return 0;			/* this chain runs */
	for (k = 0; k < max(n, 1u); k++) {
		pos[k] = n <= 1 ? v : find(var[k == n - 1][k]);
		st[k] = n ? e[k] : 0;
		if (!pos[k] || st[k] >= pos[k]->n_states)
			return -EINVAL;
	}
	for (k = 0; k < max(n, 1u); k++) {	/* every state's task(s), in chain order */
		u32 t[FX_VOICE_TASKS], m = voice_pcs(pos[k], st[k], t);

		if (!m || np + m > FX_VOICE_TASKS)
			return -EINVAL;		/* (a damaged table: nothing touched) */
		memcpy(pc + np, t, m * sizeof(*t));
		np += m;
	}
	if (off) {				/* the returns, silent meanwhile */
		state_write(off, 0);
		voice_rt[VR_MON] = 0;
		msleep(50);
	}
	if (voice_drop())			/* the running ones out */
		goto broken;
	msleep(20);
	for (k = 0; k < max(n, 1u); k++)
		state_write(pos[k], st[k]);	/* code and data */
	memset(chain_at, 0, sizeof(chain_at));
	for (k = 0; k < n; k++)
		chain_at[k] = e[k];
	voice_at = chain_at[0];
	for (unsigned int i = 0; i < fx.n; i++) {	/* the settings, each at its effect's position */
		int p = voice_place(&fx.c[i]);

		if (p < 0)
			continue;
		if (fx.c[i].raw)
			raw_apply(&fx.c[i]);
		else
			voice_setting_write(&fx.c[i], p);
	}
	for (k = 0; k < np; k++) {
		int err = ct_wm20k2_task(pc[k], FX_TASK_ADD);

		voice_task[voice_n++] = pc[k];	/* (no answer: maybe in - listed, so that it is taken out) */
		if (err) {
			voice_drop();		/* not all in: the added ones out again */
			goto broken;
		}
	}
	voice_ok = true;
	voice_route();
	return 0;
broken:
	if (voice_n)
		pr_warn("X-Fi 20K2 effects: voice change failed, %u task(s) still run (no effect routed; the next change retries)\n",
			voice_n);
	else
		pr_warn("X-Fi 20K2 effects: voice change failed (no effect routed; the next change retries)\n");
	memset(chain_at, 0, sizeof(chain_at));
	memset(chain_want, 0, sizeof(chain_want));
	v->want = voice_at = 0;
	voice_ok = false;
	voice_route();
	return -EIO;
}

/* "DSP Voice Effect": a chain of one (or none) - the load's restore (errors: the state is the one voice_set left) */
static void voice_apply(struct fx_ctl *c)
{
	unsigned int e = c->want;

	voice_set(&e, e ? 1 : 0);
}

/* a write of "DSP Voice Effect" (fx_put, under fx.lock): e alone, checked (Codex recheck 8CF6887C #2: the error was dropped).
 * 0 or an error. Its value and chain_want are committed here, only when it ran (or without a DSP: the next load applies it) -
 * a refusal before the card was touched (-EINVAL) leaves both as they were, a failure on the card (-EIO) leaves what runs
 * (Codex recheck A432851F: the value was set before the check). *note: the chain changed */
static int voice_single(unsigned int e, bool live, bool *note)
{
	struct fx_ctl *v = find(FX_VOICE);
	unsigned int old[FX_CHAIN_MAX];
	int err = 0;

	memcpy(old, chain_want, sizeof(old));
	if (live)
		err = voice_set(&e, e ? 1 : 0);	/* (-EIO leaves chain_want and FX_VOICE's want at what runs) */
	if (!err) {
		memset(chain_want, 0, sizeof(chain_want));
		chain_want[0] = e;
		if (v)
			v->want = e;
	}
	*note = memcmp(old, chain_want, sizeof(old)) != 0;
	return err;
}

/* the chain's variants are in this firmware: the six controls with FX_VOICE's states (every load) */
static void chain_check(void)
{
	static const char * const var[] = { FX_VOICE_ROUTE "Mid 1", FX_VOICE_ROUTE "Mid 2", FX_VOICE_ROUTE "Mid 3",
					    FX_VOICE_ROUTE "End 2", FX_VOICE_ROUTE "End 3", FX_VOICE_ROUTE "End 4" };
	const struct fx_ctl *v = find(FX_VOICE);

	chain_ok = false;
	if (!v)
		return;
	for (unsigned int i = 0; i < ARRAY_SIZE(var); i++) {
		const struct fx_ctl *c = find(var[i]);

		if (!c || c->n_states != v->n_states)
			return;
		for (u32 s = 0; s < c->n_states; s++)
			if (strcmp(c->st[s].label, v->st[s].label))
				return;
	}
	chain_ok = true;
}

/* all of the master's gains down to 1e-5 or back to the control's state, as glides (the CMSS-3D Type swap) */
static void master_fade(bool down)
{
	const struct fx_ctl *m = find(FX_MASTER);
	const struct fx_state *st;

	if (!m)
		return;
	st = &m->st[m->want];
	for (u32 k = 0; k < st->n; k++) {
		u32 a = op_addr(st->ops, k);

		if (!op_write(st->ops, k) || a < FX_PT_LO || a >= FX_PT_HI)
			continue;
		wr(a, down ? 0xA8 : st->ops[2 * k + 1]);
		wr(a + 0x4000, down ? 0x9892 : 0x1892);
	}
}

/* CMSS-3D for headphones or speakers: SpatialEnterHP (the start's) or SpatialEnter2.0 swapped in the DSP's task list */
static void spk_apply(struct fx_ctl *c)
{
	const struct fx_state *st = &c->st[c->want];
	const struct fx_ctl *sw = find(FX_CMSS);
	u32 old = voice_pc(c, spk_at), pc = voice_pc(c, c->want), k;
	int err;

	if (c->want == spk_at)
		return;
	if (!old || !pc || old == pc) {
		c->want = spk_at;
		return;
	}
	for (k = 0; k < st->n && (st->ops[2 * k] >> 28) != OP_TASK; k++)	/* the module's code and own data */
		if (op_write(st->ops, k))
			wr(op_addr(st->ops, k), st->ops[2 * k + 1]);
	master_fade(true);
	msleep(10);
	err = ct_wm20k2_task(pc << 16 | old, FX_TASK_SWAP);
	if (!err) {
		for (k++; k < st->n; k++)				/* its tables and working memory */
			if (op_write(st->ops, k))
				wr(op_addr(st->ops, k), st->ops[2 * k + 1]);
		spk_at = c->want;
		if (sw)
			state_write(sw, sw->want);	/* it switches both modules; the state's data has the module's own on/off */
		msleep(20);
	} else {
		c->want = spk_at;
	}
	master_fade(false);
	dev_info(fx.atc->card->dev, "X-Fi 20K2: CMSS-3D for %s%s\n", c->st[spk_at].label, err ? " (the swap failed)" : "");
}

static void apply(struct fx_ctl *c);

/*
 * ---- 5.1 speakers (ent51, 2026-11-29): Bass Redirection, crossover, subwoofer level, stereo/surround input route --------
 * Ported from ct_winmode.c (wm_br_switch_apply, wm_xover_step_once, the wm_sub ramp, wm_surround_fn), 20K2 addresses = 20K1
 * - 0x10000. The crossover walks from pass-through (~10 Hz) to the wanted frequency in ~20 % steps every 40 ms, coefficients
 * only (the filters' memory holds the music); the switch's parameter writes keep Windows' pauses (control DELAY ops) and the
 * leaving-pass-through coefficients go low-passes first, high-passes in the last pause; crossover and Subwoofer Gain are
 * written only while the switch is on. The sub level is the firmware's 0 dB values x the master's gain, ramped.
 */
#define OP_DELAY	2
#define FX_BR_SWITCH	"DSP Bass Redirection Playback Switch"
#define FX_XOVER	"DSP Crossover Frequency"
#define FX_SUB_GAIN	"DSP Subwoofer Gain Playback Switch"
#define FX_SUB_LEVEL	"DSP Subwoofer Level Playback Volume"
#define FX_ROUTE_IN	"DSP Route Input"
#define FX_MASTER_REF	0x144038		/* param 0x0e target: the master's gain (20K1 0x154038) */
#define FX_XOVER_MS	40
#define FX_XOVER_LP_OFF	0x640			/* coefficient sections from here on (per core) are the sub's low-passes */
static bool br_bypassed = true;		/* the crossover filters are pass-through (start, or after an 'off' walk) */
static void xover_fn(struct work_struct *w);
static DECLARE_DELAYED_WORK(xover_work, xover_fn);

static bool br_dependent(const struct fx_ctl *c)
{
	return !strcmp(c->name, FX_XOVER) || !strcmp(c->name, FX_SUB_GAIN);
}

/* a state's coefficient writes: lp 1 = the sub's low-passes, 0 = the rest, -1 = all */
static void coefs_part(const struct fx_state *st, int lp)
{
	for (u32 k = 0; k < st->n; k++) {
		u32 a = op_addr(st->ops, k);

		if (op_write(st->ops, k) && a >= FX_COEF_LO && a < FX_COEF_HI &&
		    (lp < 0 || ((a & 0xFFF) >= FX_XOVER_LP_OFF) == lp))
			wr(a, st->ops[2 * k + 1]);
	}
}

/* under fx.lock: one crossover step; true = more to go */
static bool xover_step_once(struct fx_ctl *c)
{
	struct fx_ctl *sw = find(FX_BR_SWITCH);
	unsigned int on = sw ? sw->want : 1, target = on ? c->want : 0, f = 10 + c->at, tf = 10 + target;

	if (c->at == target) {
		if (!on && sw && !br_bypassed) {		/* off: the switch's non-parameter words = pass-through */
			const struct fx_state *st = &sw->st[0];

			for (u32 k = 0; k < st->n; k++)
				if (op_write(st->ops, k) && !is_param(op_addr(st->ops, k)))
					wr(op_addr(st->ops, k), st->ops[2 * k + 1]);
			br_bypassed = true;
		}
		return false;
	}
	f = f < tf ? min(max(f * 6 / 5, f + 1), tf) : max(min(f * 5 / 6, f - 1), tf);
	c->at = f - 10;
	coefs_part(&c->st[c->at], -1);
	return c->at != target || (!on && sw && !br_bypassed);
}

static void xover_fn(struct work_struct *w)
{
	struct fx_ctl *c;
	bool more = false;

	mutex_lock(&fx.lock);
	c = fx.gone ? NULL : find(FX_XOVER);
	if (c && fx.live)
		more = xover_step_once(c);
	mutex_unlock(&fx.lock);
	if (more)
		schedule_delayed_work(&xover_work, msecs_to_jiffies(FX_XOVER_MS));
}

static void br_params(const struct fx_state *st, const struct fx_state *xs)	/* under fx.lock; sleeps (Windows' pauses) */
{
	u32 last = st->n;

	for (u32 k = 0; k < st->n; k++)
		if ((st->ops[2 * k] >> 28) == OP_DELAY)
			last = k;
	if (xs)
		coefs_part(xs, 1);
	for (u32 k = 0; k < st->n; k++) {
		u32 op = st->ops[2 * k] >> 28, a = op_addr(st->ops, k);

		if (op == OP_WRITE && is_param(a))
			wr(a, st->ops[2 * k + 1]);
		else if (op == OP_DELAY)
			msleep(DIV_ROUND_UP(min(st->ops[2 * k + 1], 1000000u), 1000));
		if (k == last && xs)
			coefs_part(xs, 0);
	}
	if (last == st->n && xs)
		coefs_part(xs, 0);
}

static void br_switch_apply(struct fx_ctl *sw)
{
	struct fx_ctl *x = find(FX_XOVER), *g = find(FX_SUB_GAIN);
	bool leave = sw->want && x && br_bypassed;

	if (leave)
		x->at = 0;				/* 10 Hz: next to pass-through */
	br_params(&sw->st[sw->want], leave ? &x->st[0] : NULL);
	if (leave)
		br_bypassed = false;
	if (sw->want && g)
		state_write(g, g->want);
	if (x)
		schedule_delayed_work(&xover_work, 0);
}

static u32 master_gain(void)
{
	const struct fx_ctl *m = find(FX_MASTER);
	const struct fx_state *st;

	if (!m)
		return 0x1000000;
	st = &m->st[m->want];
	for (u32 k = 0; k < st->n; k++)
		if (op_write(st->ops, k) && op_addr(st->ops, k) == FX_MASTER_REF)
			return st->ops[2 * k + 1];
	return 0x1000000;
}

/* the sub's level x the master's gain, as a ramp from where it is (a jump ticks, user 2026-11-16 on the 20K1) */
static void sub_apply(const struct fx_ctl *c)
{
	const struct fx_state *st = &c->st[c->want];
	u32 g = master_gain();

	for (u32 k = 0; k < st->n; k++) {
		u32 a = op_addr(st->ops, k), v, now, d, slope;

		if (!op_write(st->ops, k) || a < FX_PT_LO || a >= FX_PT_HI)
			continue;
		v = (u32)(((u64)st->ops[2 * k + 1] * g) >> 24);
		now = rd(a - 0x4000);
		d = v > now ? v - now : now - v;
		slope = clamp_t(u32, (u32)(((u64)d * 0x1f4) / 0x28f5c), 1, 0x7fff) | (v < now ? 0x8000 : 0);
		wr(a, v);
		wr(a + 0x4000, slope);
	}
}

/* 5.1/7.1 input: stereo sound to the card's stereo input (CMSS-3D spreads it), multichannel to the speakers' places.
 * ct_w2play.c looks at the samples (softirq) and calls ct_w2fx_surround(); the route is written from a work item. */
static bool fx_route_in;		/* the loaded firmware has FX_ROUTE_IN (lock-free for ct_w2play.c) */
static bool surr_want;
static int surr_at = -1;

static void surround_fn(struct work_struct *w)
{
	const struct fx_ctl *c;
	int want = READ_ONCE(surr_want);

	mutex_lock(&fx.lock);
	c = fx.gone ? NULL : find(FX_ROUTE_IN);
	if (c && fx.live && surr_at != want && (u32)want < c->n_states) {
		state_write(c, want);
		surr_at = want;
	}
	mutex_unlock(&fx.lock);
}
static DECLARE_WORK(surround_work, surround_fn);

bool ct_w2fx_route_input(void)
{
	return READ_ONCE(fx_route_in);
}

void ct_w2fx_surround(bool on)
{
	if (READ_ONCE(surr_want) == on)
		return;
	WRITE_ONCE(surr_want, on);
	schedule_work(&surround_work);
}

static bool follows_cmss(const struct fx_ctl *c)	/* ct_winmode.c wm_follows_cmss: a CMSS switch resets these */
{
	if (!c->slider)
		return !strcmp(c->name, FX_REC_SOURCE);
	return strstr(c->name, "CMSS") || strstr(c->name, "EAX");
}

/* under fx.lock, fx.live */
static void apply(struct fx_ctl *c)
{
	if (c->raw) {
		raw_apply(c);
		return;
	}
	if (!strcmp(c->name, FX_SPK)) {
		spk_apply(c);
		return;
	}
	if (!strcmp(c->name, CT_SVM_SWITCH)) {
		svm_apply(c);
		return;
	}
	if (!strcmp(c->name, FX_BR_SWITCH)) {
		br_switch_apply(c);
		return;
	}
	if (!strcmp(c->name, FX_XOVER)) {
		schedule_delayed_work(&xover_work, 0);	/* off: it walks when the switch goes on */
		return;
	}
	if (br_dependent(c)) {
		const struct fx_ctl *sw = find(FX_BR_SWITCH);

		if (sw && !sw->want)
			return;				/* written when the switch goes on */
	}
	if (!strcmp(c->name, FX_SUB_LEVEL) && c->slider) {
		sub_apply(c);
		return;
	}
	if (!strncmp(c->name, FX_VOICE_PRE, strlen(FX_VOICE_PRE))) {
		if (!strcmp(c->name, FX_VOICE))
			voice_apply(c);
		else if (!strcmp(c->name, FX_VOICE_LEVEL))
			voice_level();
		else if (!strcmp(c->name, FX_VOICE_MON) || !strcmp(c->name, FX_VOICE_REC))
			voice_route();
		else if (voice_setting(c))
			voice_setting_write(c, voice_place(c));
		return;
	}
	if (!strcmp(c->name, FX_BASS_LEVEL)) {
		if (on(FX_BASS_SWITCH))
			schedule_delayed_work(&bass_work, 0);
		return;
	}
	if (!strcmp(c->name, FX_BASS_SWITCH)) {
		cancel_delayed_work(&bass_work);	/* it takes fx.lock: at most it waits; 'at' is set below */
		bass_switch_write(c, find(FX_BASS_LEVEL));
		return;
	}
	if (find(FX_EAX_REC)) {			/* EAX in the recording: the route decides (ct_winmode.c wm_ctl_apply) */
		if (!strcmp(c->name, FX_EAX_SWITCH) || !strcmp(c->name, FX_EAX_MIC) || !strcmp(c->name, FX_EAX_REC) ||
		    !strcmp(c->name, FX_EAX_REC_LEVEL)) {
			eax_route();
			return;
		}
		if (!strcmp(c->name, FX_EAX_LEVEL) && !eax_hear_at)
			return;			/* written when the reverb is heard */
	}
	if (!strcmp(c->name, FX_EAX_LEVEL)) {
		if (on(FX_EAX_SWITCH))
			state_write(c, c->want);
		return;
	}
	if (!strcmp(c->name, FX_EAX_SWITCH)) {
		struct fx_ctl *l = find(FX_EAX_LEVEL);

		if (c->want && l)
			state_write(l, l->want);	/* the reverb heard again: the level chosen meanwhile */
		else
			state_write(c, 0);
		return;
	}
	if (!strcmp(c->name, FX_MONITOR))
		mm_apply(c);				/* (its level) */
	else
		state_write(c, c->want);
	if (!strcmp(c->name, FX_MASTER)) {		/* the master wrote the sub's params at the trace's level */
		const struct fx_ctl *sub = find(FX_SUB_LEVEL);

		if (sub && sub->slider && sub->want != sub->def)
			sub_apply(sub);
	}
	if (!strcmp(c->name, FX_REC_SOURCE)) {
		if (fx_line_at)
			line_taps();
		else if (fx_spdif_at)
			spdif_taps();	/* internal effect refresh, not a source selection */
	}
	if (!strcmp(c->name, FX_REC_SOURCE))
		rec_mic_publish();
	if (find(FX_EAX_REC) && (!strcmp(c->name, FX_EAX_AUDIO) || !strcmp(c->name, FX_MONITOR) ||
				 !strcmp(c->name, FX_MIC_VOLUME) || !strcmp(c->name, FX_REC_SOURCE)))
		eax_route();
	if (!strcmp(c->name, FX_MONITOR))
		voice_route();
	if (!strcmp(c->name, FX_REC_SOURCE) && !c->want) {	/* What U Hear set its own level: back on the mic, the mic's */
		struct fx_ctl *m = find(FX_MIC_VOLUME);

		if (m)
			apply(m);		/* (with the EAX recording level that follows it) */
	}
	if (!c->slider && strstr(c->name, "CMSS")) {
		for (unsigned int i = 0; i < fx.n; i++)
			if (fx.c[i].registered && fx.c[i].want != fx.c[i].def && follows_cmss(&fx.c[i]))
				apply(&fx.c[i]);
		if (fx_spdif_at)
			spdif_taps();
	}
}

/* ---- ALSA ---------------------------------------------------------------------------------------------------------- */
/* Line-In is exposed as one extra enum value; firmware states remain unchanged. */
static bool source_has_line(const struct fx_ctl *c)
{
	return fx_line_added && !c->slider && !c->raw && !c->boolean &&
	       !strcmp(c->name, FX_REC_SOURCE) && c->n_states < FX_MAX_ENUM;
}

static bool source_has_spdif(const struct fx_ctl *c)
{
	return fx_spdif_added && !c->slider && !c->raw && !c->boolean &&
	       !strcmp(c->name, FX_REC_SOURCE) &&
	       c->n_states + source_has_line(c) < FX_MAX_ENUM;
}

static void rec_source_notify(unsigned int mask)
{
	const struct fx_ctl *c = find(FX_REC_SOURCE);

	if (c && c->kctl)
		snd_ctl_notify(fx.atc->card, mask, &c->kctl->id);
}

static void line_notify(void)
{
	if (fx_line_kctl)
		snd_ctl_notify(fx.atc->card, SNDRV_CTL_EVENT_MASK_VALUE, &fx_line_kctl->id);
}

static int fx_info(struct snd_kcontrol *kc, struct snd_ctl_elem_info *ui)
{
	const char *names[FX_MAX_ENUM];
	struct fx_ctl *c = &fx.c[kc->private_value];
	unsigned int n;
	int r;

	mutex_lock(&fx.lock);
	if (fx.gone || !c->st) {		/* freed (unload / rebind): an inert boolean (Codex B3) */
		mutex_unlock(&fx.lock);
		return snd_ctl_boolean_mono_info(kc, ui);
	}
	if (c->raw) {
		ui->type = SNDRV_CTL_ELEM_TYPE_INTEGER;
		ui->count = c->st[0].n;
		ui->value.integer.min = S32_MIN;
		ui->value.integer.max = S32_MAX;
		mutex_unlock(&fx.lock);
		return 0;
	}
	if (fx.gone || c->slider || c->boolean) {
		ui->type = c->slider ? SNDRV_CTL_ELEM_TYPE_INTEGER : SNDRV_CTL_ELEM_TYPE_BOOLEAN;
		ui->count = 1;
		ui->value.integer.min = 0;
		ui->value.integer.max = c->slider ? c->n_states - 1 : 1;
		mutex_unlock(&fx.lock);
		return 0;
	}
	n = min_t(u32, c->n_states, FX_MAX_ENUM);
	for (unsigned int k = 0; k < n; k++)
		names[k] = c->st[k].label;
	if (source_has_line(c))
		names[n++] = "Line-In";
	if (source_has_spdif(c))
		names[n++] = "S/PDIF";
	r = snd_ctl_enum_info(ui, 1, n, names);
	mutex_unlock(&fx.lock);
	return r;
}

static int fx_get(struct snd_kcontrol *kc, struct snd_ctl_elem_value *uv)
{
	struct fx_ctl *c = &fx.c[kc->private_value];

	mutex_lock(&fx.lock);
	if (fx.gone || !c->st) {			/* freed (unload / rebind): nothing to show (Codex B3) */
		mutex_unlock(&fx.lock);
		return 0;
	}
	if (c->raw) {
		for (u32 j = 0; j < c->st[0].n; j++)
			uv->value.integer.value[j] = (s32)c->raw_val[j];
	} else if (c->slider || c->boolean)
		uv->value.integer.value[0] = c->want;
	else
		uv->value.enumerated.item[0] = source_has_spdif(c) && spdif_selected() ?
			c->n_states + source_has_line(c) :
			source_has_line(c) && fx_line_want ? c->n_states : c->want;
	mutex_unlock(&fx.lock);
	return 0;
}

static int fx_put(struct snd_kcontrol *kc, struct snd_ctl_elem_value *uv)
{
	struct fx_ctl *c = &fx.c[kc->private_value];
	unsigned int v;
	int r = 1;
	bool chain_note = false;

	mutex_lock(&fx.lock);
	if (fx.gone || !c->st) {
		mutex_unlock(&fx.lock);
		return -ENODEV;
	}
	if (c->raw) {				/* ct_winmode.c wm_raw_put */
		bool changed = !c->raw_set;

		for (u32 j = 0; j < c->st[0].n; j++) {
			long x = uv->value.integer.value[j];

			if (x < S32_MIN || x > S32_MAX) {
				mutex_unlock(&fx.lock);
				return -EINVAL;
			}
			changed |= c->raw_val[j] != (u32)(s32)x;
			c->raw_val[j] = (u32)(s32)x;
		}
		c->raw_set = true;
		if (fx.live && !fx.mismatch)
			raw_apply(c);
		mutex_unlock(&fx.lock);
		return changed;
	}
	if (c->slider)
		v = uv->value.integer.value[0] < 0 ? c->n_states : uv->value.integer.value[0];
	else if (c->boolean)
		v = !!uv->value.integer.value[0];
	else
		v = uv->value.enumerated.item[0];
	if (source_has_spdif(c) && v == c->n_states + source_has_line(c)) {
		r = spdif_request(true);		/* (chosen but silent: tries again) */
		if (r > 0)
			spdif_notify();
		goto out;
	}
	if (source_has_line(c) && v == c->n_states) {
		r = line_request(true);
		if (r > 0)
			line_notify();
		goto out;
	}
	if (v >= c->n_states) {
		r = -EINVAL;
		goto out;
	}
	/* Explicitly selecting Mic or What U Hear exits either capture override,
	 * including a selection equal to the underlying firmware state. */
	if (!strcmp(c->name, FX_REC_SOURCE) && (source_has_line(c) || source_has_spdif(c))) {
		bool changed = v != c->want || fx_line_want || spdif_selected();

		if (!changed) {
			r = 0;
			goto out;
		}
		c->want = v;
		if (fx_spdif_resume) {			/* chosen before the DSP is back from sleep: the load applies it */
			WRITE_ONCE(fx_spdif_resume, false);
			spdif_notify();
		}
		if (fx_line_want) {
			r = line_request(false);
			if (r < 0)
				goto out;
			if (r > 0)
				line_notify();
		}
		if (fx_spdif_at) {
			spdif_rx_stop(false);
			spdif_notify();
		}
		if (fx.live && !fx.mismatch)
			apply(c);
		r = 1;
		goto out;
	}
	/* a preset or room replaces a custom EAX room; an EQ preset or level writes the bank again: a computed bank (RAW) must
	 * not come back after a reload, and the same preset chosen again puts the recorded one back (ct_winmode.c wm_ctl_put) */
	if (!strcmp(c->name, FX_EAX_PRESET))
		for (unsigned int i = 0; i < fx.n; i++)
			if (fx.c[i].raw && strstr(fx.c[i].name, "EAX"))
				fx.c[i].raw_set = false;
	if (strstr(c->name, "DSP EQ")) {
		bool raw_on = false;

		for (unsigned int i = 0; i < fx.n; i++)
			if (fx.c[i].raw && strstr(fx.c[i].name, "DSP EQ")) {
				raw_on |= fx.c[i].raw_set;
				fx.c[i].raw_set = false;
			}
		if (v == c->want && !raw_on) {
			r = 0;
			goto out;
		}
	} else if (v == c->want && strcmp(c->name, FX_EAX_PRESET) &&	/* an EAX preset again puts its modulation back */
		   (strcmp(c->name, FX_VOICE) || (chain_len(chain_want) <= 1 && voice_ok))) {
		/* (the voice effect: its value = a chain's first - a chain of more, or a failed change, is a change; Codex
		 * recheck 6BB1BEFD #2) */
		r = 0;
		goto out;
	}
	if (!strcmp(c->name, FX_VOICE)) {		/* a single effect (or none): the chain is that one, checked */
		int err = voice_single(v, fx.live && !fx.mismatch, &chain_note);	/* (it commits c->want) */

		if (err)
			r = err;
		goto out;
	}
	c->want = v;
	if (!strcmp(c->name, FX_EAX_PRESET))
		eax_sync(c);
	if (fx.live && !fx.mismatch) {
		apply(c);
		/* an EAX preset sets the delay line of Creative's Chorus, which the voice effects borrow: theirs again */
		if (!strcmp(c->name, FX_EAX_PRESET))
			for (unsigned int i = 0; i < fx.n; i++)
				if (fx.c[i].raw && voice_setting(&fx.c[i]))
					raw_apply(&fx.c[i]);
	}
out:
	mutex_unlock(&fx.lock);
	if (chain_note && fx_chain_kctl)
		snd_ctl_notify(fx.atc->card, SNDRV_CTL_EVENT_MASK_VALUE, &fx_chain_kctl->id);
	if (r > 0 && !strcmp(c->name, FX_EAX_PRESET))	/* the Mod sliders moved */
		for (unsigned int i = 0; i < fx.n; i++)
			if (fx.c[i].kctl && !strncmp(fx.c[i].name, FX_EAX_MOD, strlen(FX_EAX_MOD)))
				snd_ctl_notify(fx.atc->card, SNDRV_CTL_EVENT_MASK_VALUE, &fx.c[i].kctl->id);
	return r;
}

/* ---- Mic Boost: the ADC's own gain (WM8775), 0..24 dB - not a firmware control. The name as the 20K1's (tray): not "DSP Mic
 * ... Capture Volume" alone, PipeWire's mic path uses the element "DSP Mic" as the input volume. Default 20 dB = what the load's
 * mic selection (hw_adc_input_select) sets. Written at once (also without a DSP) and again after every load. */
static int boost_info(struct snd_kcontrol *kc, struct snd_ctl_elem_info *ui)
{
	ui->type = SNDRV_CTL_ELEM_TYPE_INTEGER;
	ui->count = 1;
	ui->value.integer.min = 0;
	ui->value.integer.max = 24;
	return 0;
}

static int boost_get(struct snd_kcontrol *kc, struct snd_ctl_elem_value *uv)
{
	uv->value.integer.value[0] = READ_ONCE(fx_mic_boost);
	return 0;
}

static int boost_put(struct snd_kcontrol *kc, struct snd_ctl_elem_value *uv)
{
	long db = uv->value.integer.value[0];

	if (db < 0 || db > 24)
		return -EINVAL;
	if (db == READ_ONCE(fx_mic_boost))
		return 0;
	WRITE_ONCE(fx_mic_boost, db);
	if (fx.atc && !READ_ONCE(fx.gone)) {
		mutex_lock(&fx.lock);
		if (!fx_line_at)			/* (Line-In: the ADC has the line's gain; Line-In off writes this one) */
			ct20k2_mic_boost(fx.atc->hw, db);	/* the rear mic's analog gain, kept for Rear */
		if (fx.live && fx_mic_ok && fx_front_on)
			front_gain();
		mutex_unlock(&fx.lock);
	}
	return 1;
}

/*
 * "DSP Mic Jack": the rear or the front-panel mic (SB0880). Default rear (the load's state). 2026-11-28, from the XP 2.17 22:12
 * trace: the front-panel mic is NOT on the WM8775 (I2S receiver 4) but on I2S RECEIVER 5 (RX_CTL 0x1b5550: Windows 0x3011, our
 * boot 0x3010 = off); XP's graph records it through input converter 20 from ring slots 0x055/0x155 (receiver 5 left), the rear
 * mic through converter 24 from 0x045/0x145 (receiver 4 left). Our firmware records the mic through converter 25, fed by AMOP
 * slots 0x700/0x710 from 0x0c5/0x1c5 (receiver 4 right). Front = receiver 5 on + those two AMOPs on 0x055/0x155, and the
 * targets of params 0xa6/0xaa to 0: they mix converters 20/21 (= receiver 5) into the output - receiver 5 left on after a resume
 * was the 'buzz after resume' (io_quiet). Rear = the firmware's values back, receiver 5 off. Only if the load wrote exactly
 * the expected rear values (fx_mic_ok).
 */
/*
 * Front-panel mic, after Codex's report (~/xfi_project_codex/analysis/ti20k2/codex_frontmic/REPORT.md, 2026-11-29):
 * - our firmware's DRY recording path is SRC25: RX4 right, ring 0x0c5/0x1c5 -> AMOP 0x700/0x710 (0x133800/0x133880) -> SRC25 ->
 *   ... -> SUMs e0..e7 -> 'Mic' AMOPs 0x720..0x790 (0x133900 + 0x80 k) -> SRC36/37 -> writer 157 -> ALSA device 7
 * - the front mic = RX5 left, ring 0x055/0x155 (two sample phases), once RX5_CTL 0x1b5550 bit 0 is set (Windows 0x3011)
 * - every AMOP change is written LO then HI (the plain driver's amixer_commit_write and XP do so; our earlier LO-only writes
 *   are the suspected reason the recording never changed)
 * - RX5's own monitor gates are params 0xa6 / 0xa7 (AMOPs 0x734/0x744 <- SRC20/21): muted at once (target, slope, current = 0)
 *   BEFORE RX5 goes on, the firmware's three words back on Rear. 0xaa (RX7 left) is not ours to touch.
 * - Codex's port-map decode: entry = next index bits 24-16 | source ring bits 11-0 - the old 'bit 8' rewired the reverb; gone.
 * "DSP Mic Route Test" (hidden): bit k moves converter 18 + k to 0x055/0x155, 0 = whatever 'DSP Mic Jack' says.
 * "DSP Mic Tap Test" (hidden, Codex's recorder check): the 8 'Mic' AMOPs fed with nothing / SRC20 (front) / SRC25 (rear) directly.
 */
#define FX_IN_BASE	0x133100
#define FX_RX5_CTL	0x1B5550
#define FX_FRONT_MASK	0x80			/* converter 25 (Codex: the dry recording path) - card test pending */
static const u32 fx_gate_param[2] = { 0xA6, 0xA7 };
static u32 fx_gate_fw[2][3];			/* per gate: the load's target, slope, current */
#define FX_TAP_BASE	0x133900		/* 'Mic' AMOPs 0x720..0x790 */
static u32 fx_in_fw[16][2], fx_tap_fw[8][2];	/* the load's LO, HI */
static unsigned int fx_mic_front, fx_route_test, fx_tap_test;
static bool fx_mic_gated, fx_tap_ok;
/*
 * Line-In (2026-12-03, user: 'how about adding line-in input?'). The rear pink jack is the WM8775's combo input: mic = GPIO 14 +
 * ADC input 1 at +20 dB (the load's choice), line = input 2 (ct20k2_adc_input; the stock driver's two cases, Windows' line-in
 * mode in the 11-28 jack trace). Both converters of that ADC run in hp and ent51: SRC24 = RX4 left (0x045/0x145, read by nothing
 * at all), SRC25 = RX4 right (0x0c5/0x1c5, read only by the mic chain's inputs, params 0x5a/0x5b). The recorder's 8 AMOPs
 * (slots 0x720..0x750 -> SRC36 = left, 0x760..0x790 -> SRC37 = right; writer 157 stores 36 first = the left channel; checked
 * at every load, fx_rec_ok; analysis/tools/ti_linein_map.py) then read SRC24 / SRC25 straight (the tap test's way: 4 sample
 * phases, ring + 0x400 k): stereo, dry - no mic effects, EAX or voice, and no mono copy. The mic is off meanwhile (the jack is
 * the line): converter 25 back on the rear ADC (no front-mic route), the mic chain's inputs 0x5a/0x5b at 0, so Mic Monitor,
 * EAX and the voice effects hear nothing. Off: the recording source's AMOPs, the mic ADC with Mic Boost, then the jack's route
 * and its levels. "DSP Line-In Capture Switch" (PipeWire's input port "Line In" sets it, its other two ports clear it) and
 * "DSP Line-In Capture Volume" (the ADC's gain on the line, -12..+24 dB, 0 = the stock driver's line level).
 */
#define FX_LINE_DB_MIN	(-12)
#define FX_LINE_DB_MAX	24
static const DECLARE_TLV_DB_SCALE(fx_line_tlv, FX_LINE_DB_MIN * 100, 100, 0);

static int fx_line_db;			/* the line's ADC gain, dB */
static bool fx_line_adc;		/* the ADC was last set to the line by us (a frozen driver's load can't set it back) */
static bool fx_rec_ok;			/* this firmware's recorder and rear converters as above (mic_layout_ok) */
/* receiver 5 (front mic) may be on only while a VERIFIED playback stream runs: with it on, a converter start never ran (2026-11-29);
 * ct_wm20k2.c brackets every converter start with ct_w2fx_stream_stopping / ct_w2fx_stream_started (Codex recheck) */
static bool fx_stream_ready, fx_rx5_route;
/*
 * Front-mic level (user 2026-11-29: too loud, Mic Boost = the WM8775's analog gain does nothing to it): params 0x5a/0x5b
 * (targets 0x144168/0x14416c) are the only readers of SRC25's output - recording, Mic Monitor and the effect sends all come after
 * them. With Front on they follow Mic Boost: gain = boost - 24 dB (default +20 -> -4 dB, Boost 24 -> 0 dB, user's choice 2026-11-29;
 * hp's unity at the default was too loud, -35 dB's top -11 dB a bit quiet in ent51; Windows' own front-jack gain is -15 dB, 0x2d8575, in its graph). Rear: the load's target back (1.0). Target only: the load's slope
 * (0x22b) ramps it, as Windows' target-only writes did.
 */
static const u32 fx_mic_in_gain[2] = { 0x144168, 0x14416C };
static u32 fx_mic_in_fw[2];
static const u32 fx_front_gain[25] = {	/* round(2^24 * 10^((dB - 24) / 20)), dB = 0..24 */
	0x10270b, 0x121f98, 0x1455b6, 0x16d0e7, 0x19999a, 0x1cb943, 0x203a7e, 0x242935, 0x2892c2, 0x2d8622, 0x331427,
	0x394faf, 0x404de6, 0x48268e, 0x50f44e, 0x5ad50d, 0x65ea5a, 0x7259db, 0x804dce, 0x8ff59a, 0xa1866c, 0xb53bef,
	0xcb5918, 0xe42905, 0x1000000 };
/*
 * The front mic's jack (2026-12-02, user: Front selected with the mic in the REAR jack howled like feedback at high Mic Boost with
 * Crystalizer on): an empty front mic line picks up the front-panel cable's headphone lines, and Mic Monitor loops it back.
 * Windows ramps the front mic's DSP gain to 0 while GPIO input 8 says the jack is empty and back up on plug (jack trace 23:17);
 * so do we: jack_fn polls it, front_gain() writes 0 while empty (the load's slope ramps it). -1 = not polled yet (as plugged).
 */
static int fx_front_jack = -1;
/*
 * "DSP Mic Jack" Rear / Front / Auto (2026-12-02, user: 'if mic is in front jack then switch to it, if in rear then switch to
 * rear'). fx_mic_front = the jack in use (what mic_apply routes), fx_mic_sel = the setting. Auto, the default: Front while
 * GPIO input 8 says a plug is in the front mic jack, else Rear - 'front wins': plugging a headset in front means 'this one
 * now', pulling it falls back to the rear mic; the rear jack's sense (input 7, high = plugged) is only logged. A change needs
 * the same answer on two polls in a row (up to 2 s: a wobbly plug doesn't flip it); the first poll after a load decides at
 * once. w2_front_mic_sense=0 (front panels without jack sense): the front mic is never muted and Auto stays on Rear.
 */
#define FX_JACK_AUTO	2
static unsigned int fx_mic_sel = FX_JACK_AUTO;
static int fx_front_plug = -1;		/* input 8 as read: 1 plugged, 0 empty, -1 not polled yet */
static int fx_rear_jack = -1;		/* input 7 as read (logged only) */
static int fx_auto_seen = -1;		/* Auto: the jack the previous poll wanted, -1 = no change pending */
static bool fx_auto_first;		/* set at a load: the next poll decides without waiting */
static struct snd_kcontrol *fx_inuse_kctl;
static bool w2_front_mic_sense = true;
module_param(w2_front_mic_sense, bool, 0644);
MODULE_PARM_DESC(w2_front_mic_sense, "20K2: use the front mic jack's sense (GPIO input 8): the empty front mic muted, "
		 "Mic Jack Auto follows it (off: never muted, Auto = Rear)");

static bool auto_front(void)
{
	return READ_ONCE(w2_front_mic_sense) && fx_front_plug == 1;
}

static void front_gain(void)		/* under fx.lock */
{
	u32 g = fx_front_jack ? fx_front_gain[min(READ_ONCE(fx_mic_boost), 24u)] : 0;

	for (int i = 0; i < 2; i++)
		wr(fx_mic_in_gain[i], fx_line_at ? 0 : fx_front_on ? g : fx_mic_in_fw[i]);
}

static u32 in_addr(int i) { return FX_IN_BASE + 0x100 * (i / 2) + 0x80 * (i & 1); }
static u32 tap_addr(int i) { return FX_TAP_BASE + 0x80 * i; }

static void amop_wr(u32 lo_addr, u32 lo, u32 hi)
{
	wr(lo_addr, lo);
	wr(lo_addr + 4, hi);
}

static u32 with_x(u32 lo, u32 x) { return (lo & ~(0x3FFFu << 4)) | (x << 4); }

static void gates(bool mute)			/* RX5's monitor branches */
{
	if (mute == fx_mic_gated)
		return;
	for (int g = 0; g < 2; g++) {
		u32 p = fx_gate_param[g];

		wr(0x144000 + 4 * p, mute ? 0 : fx_gate_fw[g][0]);
		wr(0x148000 + 4 * p, mute ? 0 : fx_gate_fw[g][1]);
		wr(0x140000 + 4 * p, mute ? 0 : fx_gate_fw[g][2]);
	}
	fx_mic_gated = mute;
}

static void rx5(bool on)
{
	u32 rx = ct20k2_reg_read(fx.atc->hw, FX_RX5_CTL);

	if (rx != 0xFFFFFFFF && !!(rx & 1) != on)
		wr(FX_RX5_CTL, on ? rx | 1 : rx & ~1u);
}

/* under fx.lock, fx.live, fx_mic_ok */
static void mic_route(unsigned int mask, bool rx5_wanted)
{
	bool front = mask || rx5_wanted;

	if (front) {
		gates(true);
		rx5(true);
	}
	if (mask & 0x80) {			/* SRC25 = the mic on the front: its level first (down), then the input */
		fx_front_on = true;
		front_gain();
	}
	for (int i = 0; i < 16; i++)
		amop_wr(in_addr(i), mask >> (i / 2) & 1 ? with_x(fx_in_fw[i][0], 0x055 + 0x100 * (i & 1)) : fx_in_fw[i][0],
			fx_in_fw[i][1]);
	if (!(mask & 0x80) && fx_front_on) {
		fx_front_on = false;
		front_gain();
	}
	if (!front) {
		rx5(false);
		gates(false);
	}
	fx_rx5_route = front;
	dev_info(fx.atc->card->dev, "X-Fi 20K2: mic inputs: converters %#x (bit 0 = 18) on the front panel%s\n", mask,
		 front ? ", RX5 on, its monitor gates muted" : "");
}

static bool rec_source_mic(void)
{
	const struct fx_ctl *c = find(FX_REC_SOURCE);

	return c && c->at == 0;
}

/* the 8 'Mic' AMOPs: 0 = the load's values, 1 = null ring, 2 = SRC20 (front, ring 0x141 + phases), 3 = SRC25 (rear, 0x191) */
static void mic_tap(unsigned int t)
{
	static const u32 src_ring[4] = { 0, 0xFFE, 0x141, 0x191 };

	if (t == 2) {
		gates(true);
		rx5(true);
		fx_rx5_route = true;
	}
	if (!t) {				/* back: whatever the recording source wants now */
		const struct fx_ctl *c = find(FX_REC_SOURCE);

		if (c) {
			state_write(c, c->want);
			return;
		}
	}
	for (int i = 0; i < 8; i++)
		amop_wr(tap_addr(i), !t ? fx_tap_fw[i][0] :
			with_x(fx_tap_fw[i][0], t == 1 ? 0xFFE : src_ring[t] + 0x400 * (i & 3)), fx_tap_fw[i][1]);
}

static void mic_apply(bool front)
{
	if (!fx_stream_ready || fx_line_at)
		return;				/* remembered: ct_w2fx_stream_started / Line-In off applies it */
	unsigned int m = READ_ONCE(fx_route_test);

	mic_route(m ? m : front ? FX_FRONT_MASK : 0, front && !m);
}

/* under fx.lock: the recorder on the rear ADC - left (SRC36's 4 AMOPs) = SRC24, right (SRC37's) = SRC25, 4 sample phases each */
static void line_taps(void)
{
	/* plain reads (the Mic state's form, fx_rec_ok), not the load's words: in ent51 those are What U Hear's */
	for (int i = 0; i < 8; i++)
		amop_wr(tap_addr(i), 0x70000001 | (((i < 4 ? 0x181 : 0x191) + 0x400 * (i & 3)) << 4), 0);
}

/* Native XP Titanium port 0, observed 48 kHz consumer PCM. Keep the
 * existing AIM list. Not written: 0x1b542c / 0x1b5610, which Windows sets after the
 * receiver's start - event and interrupt ENABLES (ha20x22k.sys), we have no handler.
 * Enable the transmitter only after the playback converter starts. */
static void spdif_tx_start(void)
{
	if (!fx_spdif.output || fx_spdif_tx_at)
		return;
	fx_spdif_tx_saved[0] = rd(0x1b5400);
	fx_spdif_tx_saved[1] = rd(0x1b5408);
	fx_spdif_tx_saved[2] = rd(0x1b540c);
	if (fx_spdif_tx_saved[0] == 0xffffffff || fx_spdif_tx_saved[1] == 0xffffffff ||
	    fx_spdif_tx_saved[2] == 0xffffffff)
		return;
	wr(0x1b5400, 0x01000000);
	wr(0x1b5408, 0x02109204);
	wr(0x1b540c, 0x0000000b);
	wr(0x1b5400, 0x01000001);
	fx_spdif_tx_at = true;
	dev_info(fx.atc->card->dev, "X-Fi 20K2: experimental S/PDIF TX (48 kHz PCM)\n");
}

/*
 * S/PDIF In's receiver also on while S/PDIF is not recorded (2026-12-23, user: 'maybe even a sense for SPDIF-in'), as Windows
 * keeps it (0x1b5410 = 0x1010001 from its start on): only then does its status say whether a signal arrives, 0x1b5414 bit 8 =
 * locked. Seen on the card: 0x10100 / 0x11100 / 0x10103 with a signal, 0x10000 / 0x10002 / 0x10003 without. No clock tracker,
 * no input map entry: nothing in the loads (hp, ent51, ent71) reads this receiver's places until spdif_rx_start.
 * Under fx.lock; off again before a (re)load or sleep (spdif_stop).
 */
static bool fx_spdif_idle;
static u32 fx_spdif_idle_saved;
static void spdif_idle_start(void)
{
	u32 v;

	if (!fx_spdif.input || fx_spdif_idle || fx_spdif_at)
		return;
	v = rd(0x1b5410);
	if (v == 0xffffffff)
		return;
	fx_spdif_idle_saved = v;
	wr(0x1b5410, v & ~1u);
	wr(0x1b5410, 0x01010001);
	WRITE_ONCE(fx_spdif_idle, true);
}

static void spdif_taps(void)
{
	for (int i = 0; i < 8; i++)
		amop_wr(tap_addr(i), ct_spdif_tap(2, i), 0);
}

/*
 * The input's converters 2/3 (left / right) started over (2026-12-22): the load arms them (CTL 0x524 / 0x124: waiting for a clock)
 * while the receiver is off and its clock tracking points elsewhere. Windows arms them only after both are on (XP trace
 * 20261127_221212, 34 s), the plain driver enables them after its SRT too (ctatc.c atc_connect_dai). Windows' own restart, as it
 * does at any time while sound plays and as the load has it: stop, take the pair out of the enables, positions, arm, enable all
 * pairs together (which changes nothing for the ones that run).
 */
#define FX_SRC(n)	(0x1A0000 + 0x100 * (n))
#define FX_SRC_IP	0x1A102C	/* converters 0-31: pending bits, written back = cleared */
#define FX_SRC_ENB	0x1A282C	/* converters 0-31: enables */
#define FX_SRC_ENBSTAT	0x1A202C	/* bit 0: a joint enable is still being carried out */
#define FX_SRC_ENBSA	0x1A232C	/* joint enable, a bit per group */
static int spdif_arm(void)
{
	static const u32 ctl[2] = { 0x524, 0x124 };
	u32 st = 1;

	/* a joint enable still running, and it never ends: out before anything is touched (Codex recheck A3) */
	for (int i = 0; i < 100 && (st & 1); i++) {
		st = rd(FX_SRC_ENBSTAT);
		if (st == 0xffffffff)
			return -ENODEV;
		if (st & 1)
			udelay(10);
	}
	if (st & 1)
		return -ETIMEDOUT;
	st = 1;

	for (u32 n = 2; n < 4; n++) {
		wr(FX_SRC_IP, 1u << n);
		wr(FX_SRC(n), 0);
	}
	for (int i = 0; i < 100 && (st & 1); i++) {
		st = rd(FX_SRC_ENBSTAT);
		if (st == 0xffffffff)
			return -ENODEV;
		if (st & 1)
			udelay(10);
	}
	if (st & 1)
		return -ETIMEDOUT;		/* an enable that never ends: not into it, sound may be playing (Codex review A3) */
	wr(FX_SRC_ENB, ~(3u << 2));
	for (u32 n = 2; n < 4; n++) {
		wr(FX_SRC(n) + 0x10, 0x200);		/* CA */
		wr(FX_SRC(n) + 0x14, 0);		/* CF */
		wr(FX_SRC(n) + 0x18, 0);		/* SA */
		wr(FX_SRC(n) + 0x1C, 0x1000);		/* LA */
		wr(FX_SRC(n) + 0x04, 0x200);		/* CCR */
		wr(FX_SRC(n), ctl[n - 2]);
	}
	wr(FX_SRC_ENBSA, 0xffffffff);
	return 0;
}

/* the receiver, its routes and its clock tracker as they were before spdif_rx_start */
static void spdif_rx_undo(void)
{
	wr(0x1b5410, fx_spdif_rx_saved[0] & ~1u);
	for (unsigned int i = 0; i < 16; i++)
		amop_wr(ct_spdif_ingress_addr(true, 2, i), fx_spdif.ingress[i], 0);
	wr(0x1b5420, fx_spdif_rx_saved[1]);
	wr(0x1b5410, fx_spdif_rx_saved[0]);
}

static int spdif_rx_start(void)
{
	int e;

	fx_spdif_rx_saved[0] = rd(0x1b5410);
	fx_spdif_rx_saved[1] = rd(0x1b5420);
	if (fx_spdif_rx_saved[0] == 0xffffffff || fx_spdif_rx_saved[1] == 0xffffffff)
		return -ENODEV;
	/* Only the verified optical input AMOP operands change, only while
	 * capturing S/PDIF. Older firmware files work without rebuilding.
	 * LO and HI, as every AMOP change (the front-mic block); HI is 0 (ct_spdif_check).
	 * Then Windows' order: receiver, its clock tracking (SRT) on converters 2/3, the converters. */
	wr(0x1b5410, fx_spdif_rx_saved[0] & ~1u);
	for (unsigned int i = 0; i < 16; i++)
		amop_wr(ct_spdif_ingress_addr(true, 2, i),
			with_x(fx_spdif.ingress[i], 0x005 + 0x80 * (i / 8) + 0x100 * (i % 8)), 0);
	wr(0x1b5410, 0x01010001);
	wr(0x1b5420, 0x10000000);
	wr(0x1b5420, 0x11020203);
	e = spdif_arm();
	if (e) {
		if (e != -ENODEV)		/* (gone: nothing to put back) */
			spdif_rx_undo();
		return e;
	}
	fx_spdif_at = true;
	spdif_taps();
	rec_mic_publish();
	/* what the receiver sees (Windows reads the status too: 0x10000 in every trace, none had a cable); a converter's low
	 * digit goes from 4 (waiting for a clock) to 5 when it runs, as the mic's */
	msleep(50);
	dev_info(fx.atc->card->dev, "X-Fi 20K2: experimental S/PDIF RX port 0: receiver status %#x, converters 2/3 %#x %#x\n",
		 rd(0x1b5414), rd(FX_SRC(2)), rd(FX_SRC(3)));
	return 0;
}

/* fx.lock held. No writes when the card reads all ones. Restore before
 * a reload/start, so neither the temporary RX nor TX affects startup. */
static void spdif_rx_stop(bool restore_rec)
{
	if (!fx_spdif_at)
		return;
	fx_spdif_at = false;
	if (!fx.gone && rd(0x1b5410) != 0xffffffff) {
		const struct fx_ctl *c = find(FX_REC_SOURCE);

		if (restore_rec && c)
			state_write(c, c->want);
		spdif_rx_undo();
	}
	rec_mic_publish();
}

static void spdif_stop(bool restore_rec)
{
	bool was_on = fx_spdif_at;

	spdif_rx_stop(restore_rec);
	if (was_on && !fx.gone) {
		spdif_notify();
		rec_source_notify(SNDRV_CTL_EVENT_MASK_VALUE);
	}
	if (fx_spdif_idle && !fx.gone && rd(0x1b5410) != 0xffffffff)
		wr(0x1b5410, fx_spdif_idle_saved);
	WRITE_ONCE(fx_spdif_idle, false);
	if (fx_spdif_tx_at && !fx.gone && rd(0x1b5400) != 0xffffffff) {
		wr(0x1b5400, fx_spdif_tx_saved[0] & ~1u);
		wr(0x1b5408, fx_spdif_tx_saved[1]);
		wr(0x1b540c, fx_spdif_tx_saved[2]);
		wr(0x1b5400, fx_spdif_tx_saved[0]);
	}
	fx_spdif_tx_at = false;
}

/* under fx.lock, fx.live, fx_mic_ok, fx_rec_ok; sleeps (I2C). The mic chain stays at 0 while the ADC changes inputs. */
static void line_set(bool on)
{
	if (on == fx_line_at)
		return;
	if (on) {
		fx_line_at = true;
		fx_tap_test = 0;			/* (a diagnostic tap ends: the recorder is the line's now) */
		front_gain();				/* the mic chain's inputs to 0 first */
		if (fx_rx5_route || fx_front_on)
			mic_route(0, false);		/* converter 25 back on the rear ADC: the line's right */
		ct20k2_adc_input(fx.atc->hw, true, READ_ONCE(fx_line_db));
		WRITE_ONCE(fx_line_adc, true);
		line_taps();
	} else {
		const struct fx_ctl *c = find(FX_REC_SOURCE);

		if (c)
			state_write(c, c->want);	/* the recording source's inputs back */
		ct20k2_adc_input(fx.atc->hw, false, READ_ONCE(fx_mic_boost));	/* the mic, with the chain still at 0 */
		WRITE_ONCE(fx_line_adc, false);
		fx_line_at = false;
		if (READ_ONCE(fx_mic_front) || READ_ONCE(fx_route_test))
			mic_apply(READ_ONCE(fx_mic_front));	/* the front route first (with its level), once a stream runs */
		front_gain();				/* the mic chain's inputs: the front mic's level, or the load's */
	}
	rec_mic_publish();
	if (find(FX_EAX_REC))
		eax_route();
	dev_info(fx.atc->card->dev, "X-Fi 20K2: line-in %s\n", on ?
		 "on: the rear jack at line level (ADC input 2), recorded in stereo (converters 24/25), the mic off" :
		 "off: the mic back on the rear ADC and in the recording");
}

/* under fx.lock, the load's end: the ADC as fx_line_at says - a line left on by a frozen driver's load back to the mic, else the
 * mic's gain (the load's mic selection set +20 dB). Codex recheck 77301A6E #1: done after the unlock, a Line-In chosen in between
 * (line_put, the switch exists on a reload) was switched back to the mic here - the recorder on the line, the ADC on the mic. */
static void line_adc_settle(void)
{
	if (fx_line_at)
		return;
	if (READ_ONCE(fx_line_adc)) {
		ct20k2_adc_input(fx.atc->hw, false, READ_ONCE(fx_mic_boost));
		WRITE_ONCE(fx_line_adc, false);
	} else if (READ_ONCE(fx_mic_boost) != 20)
		ct20k2_mic_boost(fx.atc->hw, READ_ONCE(fx_mic_boost));
}

/* the load's last writes: the 16 ingress AMOPs (each must read an I2S slot), the 8 'Mic' AMOPs (Codex's values), the gates */
static bool mic_layout_ok(const u8 *d, size_t off)
{
	u32 in[16][2] = { { 0 } }, tap[8][2] = { { 0 } }, gate[2][3] = { { 0 } };
	u32 in_seen = 0, tap_seen = 0, gate_seen = 0;	/* which words the load really wrote (Codex recheck B8: a zero was taken as data) */
	u32 tap_src[8] = { 0 };			/* Line-In: the converter each recorder AMOP's slot feeds (SRC input map, last write) */

	fx_rec_ok = false;
	for (size_t p = 32; p + 8 <= off; p += 8) {
		u32 w0 = get_unaligned_le32(d + p), a = w0 & 0x0FFFFFFF, v = get_unaligned_le32(d + p + 4);

		if (w0 >> 28 != OP_WRITE)
			continue;
		/* SRC_IMAP 0x1a0008 + 0x100 i: ARC slot bits 0-11, converter bits 24-31; the recorder's slots 0x720 + 0x10 k */
		if (a >= 0x1A0008 && a < 0x1A0008 + 0x100 * 256 && !((a - 0x1A0008) & 0xFF) && (v & 0xFFF) >= 0x720 &&
		    (v & 0xFFF) < 0x7A0 && !(v & 0xF))
			tap_src[((v & 0xFFF) - 0x720) / 0x10] = v >> 24;
		if (a >= FX_IN_BASE && a < FX_IN_BASE + 0x800 && !(a & 0x7B)) {
			u32 i = (a - FX_IN_BASE) / 0x80;

			in[i][!!(a & 4)] = v;
			in_seen |= 1u << (2 * i + !!(a & 4));
		}
		if (a >= FX_TAP_BASE && a < FX_TAP_BASE + 0x400 && !(a & 0x7B)) {
			u32 i = (a - FX_TAP_BASE) / 0x80;

			tap[i][!!(a & 4)] = v;
			tap_seen |= 1u << (2 * i + !!(a & 4));
		}
		for (int g = 0; g < 2; g++)
			for (int k = 0; k < 3; k++)
				if (a == (u32[]){ 0x144000, 0x148000, 0x140000 }[k] + 4 * fx_gate_param[g]) {
					gate[g][k] = v;
					gate_seen |= 1u << (3 * g + k);
				}
	}
	if (in_seen != 0xFFFFFFFF || gate_seen != 0x3F)
		return false;			/* the 16 LO+HI ingress pairs and the gates' target/slope/current, all written */
	for (int i = 0; i < 16; i++) {
		u32 x = (in[i][0] >> 4) & 0x3FFF;

		if ((x & 0xF) != 5 || x >= 0x400)
			return false;
	}
	/* the roles too (Codex B8): converter 25 on the WM8775's right lane, the gates a6/a7 on converter 20/21's branches */
	if (((in[14][0] >> 4) & 0x3FFF) != 0x0C5 || ((in[15][0] >> 4) & 0x3FFF) != 0x1C5)
		return false;
	{
		static const u32 gate_slot[2] = { 0x734, 0x744 }, gate_x[2] = { 0x474, 0x484 };
		u32 g[2] = { 0, 0 };

		for (size_t p = 32; p + 8 <= off; p += 8) {
			u32 w0 = get_unaligned_le32(d + p), a = w0 & 0x0FFFFFFF;

			for (int i = 0; i < 2; i++)
				if (w0 >> 28 == OP_WRITE && a == 0x130000 + 8 * gate_slot[i])
					g[i] = get_unaligned_le32(d + p + 4);
		}
		for (int i = 0; i < 2; i++)
			if (((g[i] >> 4) & 0x3FFF) != gate_x[i] || (g[i] >> 18) != (0x1000 | fx_gate_param[i]))
				return false;
	}
	/* the 8 'Mic' AMOPs are only the diagnostic tap's: hp reads the DSP outputs 0xe0c.., ent51 its mixer chain 0x194.. (2026-11-29:
	 * the front-mic route itself - converter 25, receiver 5, gates a6/a7, level 5a/5b - is the same in both) */
	fx_tap_ok = tap_seen == 0xFFFF;
	for (int i = 0; i < 8; i++)
		if (((tap[i][0] >> 4) & 0x3FFF) != 0xE0C + 0x10 * i)
			fx_tap_ok = false;
	/* Line-In: the recorder's 8 AMOPs feed SRC36 (left) / SRC37 (right), converter 24 on the rear ADC's left lane (25's right
	 * lane is checked above), and the Recording Source's Mic state writes them as plain 'X x 1' reads (LO 0x7000xxx1, HI 0).
	 * (2026-12-18, as on the 20K1: the Mic STATE, not the load's last values - ent51's load leaves What U Hear's 0x6858.. there,
	 * so Line-In was hp-only and in ent51 a switch registered by an earlier hp load silently did nothing.) */
	fx_rec_ok = tap_seen == 0xFFFF && ((in[12][0] >> 4) & 0x3FFF) == 0x045 && ((in[13][0] >> 4) & 0x3FFF) == 0x145;
	for (int i = 0; i < 8; i++)
		if (tap_src[i] != (i < 4 ? 36u : 37u))
			fx_rec_ok = false;
	{
		const struct fx_ctl *rc = find(FX_REC_SOURCE);
		const struct fx_state *mic = NULL;

		for (u32 k = 0; rc && k < rc->n_states; k++)
			if (!strcmp(rc->st[k].label, "Mic"))
				mic = &rc->st[k];
		if (!mic || mic->n != 16)
			fx_rec_ok = false;
		for (u32 k = 0; fx_rec_ok && k < 16; k++) {
			u32 a = mic->ops[2 * k] & 0x0FFFFFFF, v = mic->ops[2 * k + 1];

			if (mic->ops[2 * k] >> 28 != OP_WRITE || a != FX_TAP_BASE + 0x80 * (k / 2) + 4 * (k & 1) ||
			    (k & 1 ? v != 0 : (v & ~(0x3FFFu << 4)) != 0x70000001))
				fx_rec_ok = false;
		}
	}
	memcpy(fx_in_fw, in, sizeof(in));
	memcpy(fx_tap_fw, tap, sizeof(tap));
	memcpy(fx_gate_fw, gate, sizeof(gate));
	fx_mic_gated = false;
	fx_front_on = false;
	fx_mic_in_fw[0] = fx_mic_in_fw[1] = 0;
	for (size_t p = 32; p + 8 <= off; p += 8) {
		u32 w0 = get_unaligned_le32(d + p), a = w0 & 0x0FFFFFFF;

		for (int i = 0; i < 2; i++)
			if (w0 >> 28 == OP_WRITE && a == fx_mic_in_gain[i])
				fx_mic_in_fw[i] = get_unaligned_le32(d + p + 4);
	}
	return fx_mic_in_fw[0] && fx_mic_in_fw[1];
}

static int rtest_info(struct snd_kcontrol *kc, struct snd_ctl_elem_info *ui)
{
	ui->type = SNDRV_CTL_ELEM_TYPE_INTEGER;
	ui->count = 1;
	ui->value.integer.min = 0;
	ui->value.integer.max = 255;
	return 0;
}

static int rtest_get(struct snd_kcontrol *kc, struct snd_ctl_elem_value *uv)
{
	uv->value.integer.value[0] = READ_ONCE(fx_route_test);
	return 0;
}

static int rtest_put(struct snd_kcontrol *kc, struct snd_ctl_elem_value *uv)
{
	long v = uv->value.integer.value[0];
	int e = 1;

	if (v < 0 || v > 255)
		return -EINVAL;
	if (!fx.atc)
		return -ENODEV;
	mutex_lock(&fx.lock);
	if (!fx.live || !fx_mic_ok || fx_line_at)
		e = -EBUSY;			/* not applied: say so (Codex: it used to cache and report success); Line-In: no mic routes */
	else {
		WRITE_ONCE(fx_route_test, v);
		mic_apply(READ_ONCE(fx_mic_front));
	}
	mutex_unlock(&fx.lock);
	return e;
}

static const struct snd_kcontrol_new fx_rtest_ctl = {
	.iface = SNDRV_CTL_ELEM_IFACE_CARD,
	.name = "DSP Mic Route Test",
	.info = rtest_info,
	.get = rtest_get,
	.put = rtest_put,
};
static bool fx_rtest_added;

static int ttest_info(struct snd_kcontrol *kc, struct snd_ctl_elem_info *ui)
{
	static const char *const names[] = { "Normal", "Silence", "Front tap", "Rear tap" };

	return snd_ctl_enum_info(ui, 1, 4, names);
}

static int ttest_get(struct snd_kcontrol *kc, struct snd_ctl_elem_value *uv)
{
	uv->value.enumerated.item[0] = READ_ONCE(fx_tap_test);
	return 0;
}

static int ttest_put(struct snd_kcontrol *kc, struct snd_ctl_elem_value *uv)
{
	unsigned int v = uv->value.enumerated.item[0];
	int e = 1;

	if (v > 3)
		return -EINVAL;
	if (!fx.atc)
		return -ENODEV;
	mutex_lock(&fx.lock);
	if (v == fx_tap_test)
		e = 0;				/* off while off: nothing to undo (Codex B8: it rewrote the Mic AMOPs under What U Hear) */
	else if (!fx.live || !fx_mic_ok || fx_spdif_at || (v && (!fx_tap_ok || !rec_source_mic() || fx_line_at)) || (v == 2 && !fx_stream_ready))
		e = -EBUSY;			/* only on hp's Mic recording source, whose AMOPs these are (not Line-In's); the front tap with a running stream */
	else {
		WRITE_ONCE(fx_tap_test, v);
		mic_tap(v);
		if (!v)
			mic_apply(READ_ONCE(fx_mic_front));	/* RX5 / gates back to what the jack setting wants */
		dev_info(fx.atc->card->dev, "X-Fi 20K2: mic tap test %u\n", v);
	}
	mutex_unlock(&fx.lock);
	return e;
}

static const struct snd_kcontrol_new fx_ttest_ctl = {
	.iface = SNDRV_CTL_ELEM_IFACE_CARD,
	.name = "DSP Mic Tap Test",
	.info = ttest_info,
	.get = ttest_get,
	.put = ttest_put,
};
static bool fx_ttest_added;

static int jack_info(struct snd_kcontrol *kc, struct snd_ctl_elem_info *ui)
{
	static const char *const names[] = { "Rear", "Front", "Auto" };	/* (Rear/Front keep 0/1: saved states) */

	return snd_ctl_enum_info(ui, 1, 3, names);
}

static int jack_get(struct snd_kcontrol *kc, struct snd_ctl_elem_value *uv)
{
	uv->value.enumerated.item[0] = READ_ONCE(fx_mic_sel);
	return 0;
}

static void inuse_notify(void)			/* the tray shows which jack Auto uses */
{
	struct snd_kcontrol *k = READ_ONCE(fx_inuse_kctl);

	if (k && fx.atc)
		snd_ctl_notify(fx.atc->card, SNDRV_CTL_EVENT_MASK_VALUE, &k->id);
}

static int jack_put(struct snd_kcontrol *kc, struct snd_ctl_elem_value *uv)
{
	unsigned int v = uv->value.enumerated.item[0];
	bool front, changed;

	if (v > FX_JACK_AUTO)
		return -EINVAL;
	if (v == READ_ONCE(fx_mic_sel))
		return 0;
	if (!fx.atc)
		return -ENODEV;
	mutex_lock(&fx.lock);
	if (fx.live && !fx_mic_ok) {			/* this mode's graph has no front route: not cached either (Codex B8) */
		mutex_unlock(&fx.lock);
		return -EBUSY;
	}
	WRITE_ONCE(fx_mic_sel, v);
	fx_auto_seen = -1;
	/* Auto before the first poll: the jack in use stays, the poll decides */
	front = v == FX_JACK_AUTO ? (fx_front_plug < 0 ? !!fx_mic_front : auto_front()) : v;
	changed = front != !!fx_mic_front;
	WRITE_ONCE(fx_mic_front, front);
	if (fx.live && changed)
		mic_apply(front);
	mutex_unlock(&fx.lock);
	if (changed)
		inuse_notify();
	return 1;
}

static const struct snd_kcontrol_new fx_jack_ctl = {
	.iface = SNDRV_CTL_ELEM_IFACE_MIXER,
	.name = "DSP Mic Jack",
	.info = jack_info,
	.get = jack_get,
	.put = jack_put,
};
static bool fx_jack_added;

/* "DSP Mic Jack In Use" (read only, not in alsamixer): the jack the mic is recorded from now - with Auto, the one it chose */
static int inuse_info(struct snd_kcontrol *kc, struct snd_ctl_elem_info *ui)
{
	static const char *const names[] = { "Rear", "Front" };

	return snd_ctl_enum_info(ui, 1, 2, names);
}

static int inuse_get(struct snd_kcontrol *kc, struct snd_ctl_elem_value *uv)
{
	uv->value.enumerated.item[0] = READ_ONCE(fx_mic_front) ? 1 : 0;
	return 0;
}

static const struct snd_kcontrol_new fx_inuse_ctl = {
	.iface = SNDRV_CTL_ELEM_IFACE_CARD,
	.access = SNDRV_CTL_ELEM_ACCESS_READ,
	.name = "DSP Mic Jack In Use",
	.info = inuse_info,
	.get = inuse_get,
};
static bool fx_inuse_added;

/* Auto (jack_fn): route the jack the poll wants; a change needs the same answer twice, the first poll after a load at once */
static void jack_auto(void)
{
	bool want, changed = false;

	mutex_lock(&fx.lock);
	want = auto_front();
	if (READ_ONCE(fx_mic_sel) != FX_JACK_AUTO || !fx.live || !fx_mic_ok || want == !!fx_mic_front) {
		fx_auto_seen = -1;
	} else if (fx_auto_first || fx_auto_seen == want) {
		WRITE_ONCE(fx_mic_front, want);
		mic_apply(want);
		fx_auto_seen = -1;
		changed = true;
	} else {
		fx_auto_seen = want;		/* once more on the next poll */
	}
	fx_auto_first = false;
	mutex_unlock(&fx.lock);
	if (changed) {
		dev_info(fx.atc->card->dev, "X-Fi 20K2: mic jack Auto -> %s\n", want ? "front" : "rear");
		inuse_notify();
	}
}

/*
 * "DSP Auto Mute Speakers" (SB0880): the speakers (GPIO 11) off while the front-panel headphones are in (GPIO input 13 low),
 * polled once a second like Windows (cthw20k2.c ct20k2_speakers). Off by default, as on the 20K1. The poll runs only while the
 * DSP is live; unload turns the speakers back on.
 */
#define FX_JACK_MS	1000
static bool fx_auto_mute, fx_mute_added;
static int fx_spk_on = -1;		/* what the poll last wrote, -1 = nothing yet */
/*
 * "DSP Rear Override Playback Switch" (2026-12-18, as on the 20K1: ct_winmode.c): PipeWire's port sets it ('Rear Output'
 * on, 'Front Headphones' off). On = the speakers play despite Auto-Mute and the front panel's headphones (output 12) are
 * off: the user picked the speakers with headphones in. Off acts at once and before the new port's volume (the put runs
 * the poll and waits for it), on only FX_OVR_ON_MS later (WirePlumber's ~0.16 s on Rear Output after every DSP start, the
 * autostart's alsactl restore). Replaces the tray's 'DSP Front Headphones' switch of the same day. Kept across a DSP reload
 * (PipeWire only writes it on a port change); reset with the card.
 */
#define FX_OVR_ON_MS	300
/* (card test 2026-12-18 18:37) the order was right (speakers muted 3 ms before the new volume), the burst stayed: an output's
 * mute takes ~100 ms to act (the 20K1's GPIO 6 measured so). So the output that goes off does it in the put and the put waits
 * FX_OVR_SETTLE_MS before returning (ACP sets the port's volume after it); the output that comes on does it after that volume:
 * the speakers FX_OVR_ON_MS after 'on', the front panel FX_FRONT_ON_MS after 'off'. */
#define FX_OVR_SETTLE_MS	200
#define FX_FRONT_ON_MS	50
static bool fx_rear_ovr, fx_rear_ovr_on;	/* the control / the speakers' override in effect */
static bool fx_front_off;			/* the front panel off for the override (on at once, off delayed) */
static int fx_fhp_on = -1;		/* output 12 as the poll last wrote it, -1 = nothing yet */
static void jack_fn(struct work_struct *w);
static DECLARE_DELAYED_WORK(jack_work, jack_fn);
/*
 * "Front Headphone Jack" (issue #6, as on the 20K1: ct_winmode.c): input 13 as a standard ALSA jack control (iface CARD,
 * read-only) for PipeWire's Front Headphones port (xfi-dsp-headphones.conf) and the tray's ent51 -> hp switch. Created with
 * the card (ct_w2play_create): PipeWire probes jacks once, at boot maybe before the DSP runs. Off until the poll runs; the
 * poll runs while the DSP is live, Auto-Mute on or off.
 */
static bool fx_hp_jack;
static struct snd_kcontrol *fx_hp_jack_kctl;

static int hp_jack_get(struct snd_kcontrol *kc, struct snd_ctl_elem_value *uv)
{
	uv->value.integer.value[0] = READ_ONCE(fx_hp_jack);
	return 0;
}

static const struct snd_kcontrol_new fx_hp_jack_ctl = {
	.iface = SNDRV_CTL_ELEM_IFACE_CARD,
	.name = "Front Headphone Jack",
	.access = SNDRV_CTL_ELEM_ACCESS_READ,
	.info = snd_ctl_boolean_mono_info,
	.get = hp_jack_get,
};

/*
 * "Jack Inputs" (read-only, iface CARD: not in alsamixer; 2026-12-23, user: a plug diagram in the tray, as Creative's console
 * has): the GPIO inputs as the poll below read them, bit n = input n, -1 = not read yet. Windows' driver (ha20x22k.sys
 * 0x5c857) senses the four speaker jacks on one input each, next to 13 / 8 / 7 (front headphones, front mic, rear mic/line).
 * All inputs, as the tray knows which is which: only GPIO_CTRL's outputs (0xd802) are left out. Above them the optical jacks,
 * which have no plug sense: S/PDIF In's receiver on and locked on a signal, S/PDIF Out sending.
 */
#define FX_JACK_INPUTS	(0xffff & ~0xd802)
#define FX_JACK_SPDIF_SIGNAL	(1 << 16)
#define FX_JACK_SPDIF_RX	(1 << 17)
#define FX_JACK_SPDIF_TX	(1 << 18)
static int fx_jack_in = -1;
static struct snd_kcontrol *fx_jack_in_kctl;

static int jack_in_info(struct snd_kcontrol *kc, struct snd_ctl_elem_info *ui)
{
	ui->type = SNDRV_CTL_ELEM_TYPE_INTEGER;
	ui->count = 1;
	ui->value.integer.min = -1;
	ui->value.integer.max = 0x7ffff;
	return 0;
}

static int jack_in_get(struct snd_kcontrol *kc, struct snd_ctl_elem_value *uv)
{
	uv->value.integer.value[0] = READ_ONCE(fx_jack_in);
	return 0;
}

static const struct snd_kcontrol_new fx_jack_in_ctl = {
	.iface = SNDRV_CTL_ELEM_IFACE_CARD,
	.name = "Jack Inputs",
	.access = SNDRV_CTL_ELEM_ACCESS_READ,
	.info = jack_in_info,
	.get = jack_in_get,
};

static const struct snd_kcontrol_new fx_ovr_ctl;	/* below, with its callbacks */

void ct_w2fx_jack_create(struct ct_atc *atc)
{
	struct snd_kcontrol *k = snd_ctl_new1(&fx_hp_jack_ctl, NULL);

	if (!k || snd_ctl_add(atc->card, k)) {		/* (snd_ctl_add frees it on failure) */
		dev_warn(atc->card->dev, "X-Fi 20K2: Front Headphone Jack control not created\n");
		return;
	}
	WRITE_ONCE(fx_hp_jack, false);
	fx_hp_jack_kctl = k;
	WRITE_ONCE(fx_rear_ovr, false);
	WRITE_ONCE(fx_rear_ovr_on, false);
	WRITE_ONCE(fx_front_off, false);
	if (snd_ctl_add(atc->card, snd_ctl_new1(&fx_ovr_ctl, NULL)))	/* (frees it on failure; NULL = -EINVAL) */
		dev_warn(atc->card->dev, "X-Fi 20K2: Rear Override control not created\n");
	WRITE_ONCE(fx_jack_in, -1);
	k = snd_ctl_new1(&fx_jack_in_ctl, NULL);
	if (snd_ctl_add(atc->card, k))
		dev_warn(atc->card->dev, "X-Fi 20K2: Jack Inputs control not created\n");
	else
		fx_jack_in_kctl = k;
}

/* no DSP, no poll: the last pins would stay on show (Codex review B2) */
static void jack_in_unknown(void)
{
	if (READ_ONCE(fx_jack_in) == -1)
		return;
	WRITE_ONCE(fx_jack_in, -1);
	if (fx_jack_in_kctl)
		snd_ctl_notify(fx.atc->card, SNDRV_CTL_EVENT_MASK_VALUE, &fx_jack_in_kctl->id);
}

static void jack_fn(struct work_struct *w)
{
	u32 d, rx = 0;
	bool on;
	int fj, plug, rj, in;

	if (!fx.atc || READ_ONCE(fx.gone) || !READ_ONCE(fx.live))
		return;
	d = ct20k2_gpio_data(fx.atc->hw);
	if (d == 0xFFFFFFFF) {
		jack_in_unknown();
		return;				/* the card stopped answering: no more polls */
	}
	in = d & FX_JACK_INPUTS;
	if (READ_ONCE(fx_spdif_idle)) {
		rx = rd(0x1b5414);
		if (rx != 0xFFFFFFFF)
			in |= FX_JACK_SPDIF_RX | (rx & (1 << 8) ? FX_JACK_SPDIF_SIGNAL : 0);
	}
	if (READ_ONCE(fx_spdif_tx_at))
		in |= FX_JACK_SPDIF_TX;
	if (in != READ_ONCE(fx_jack_in)) {
		if ((in ^ READ_ONCE(fx_jack_in)) & (FX_JACK_SPDIF_RX | FX_JACK_SPDIF_SIGNAL) && in & FX_JACK_SPDIF_RX)
			dev_info(fx.atc->card->dev, "X-Fi 20K2: S/PDIF In: %s (receiver status %#x)\n",
				 in & FX_JACK_SPDIF_SIGNAL ? "a signal" : "no signal", rx);
		WRITE_ONCE(fx_jack_in, in);
		if (fx_jack_in_kctl)
			snd_ctl_notify(fx.atc->card, SNDRV_CTL_EVENT_MASK_VALUE, &fx_jack_in_kctl->id);
	}
	if (!(d & (1 << 13)) != READ_ONCE(fx_hp_jack)) {	/* input 13 low = front headphones in */
		WRITE_ONCE(fx_hp_jack, !(d & (1 << 13)));
		if (fx_hp_jack_kctl)
			snd_ctl_notify(fx.atc->card, SNDRV_CTL_EVENT_MASK_VALUE, &fx_hp_jack_kctl->id);
	}
	if (fx.atc->hw->model == CTSB0880 && !READ_ONCE(fx_front_off) != fx_fhp_on) {
		fx_fhp_on = !READ_ONCE(fx_front_off);
		ct20k2_front_hp(fx.atc->hw, fx_fhp_on);
		dev_info(fx.atc->card->dev, "X-Fi 20K2: front headphones output %s\n", fx_fhp_on ? "on" : "off");
	}
	on = !(READ_ONCE(fx_auto_mute) && !(d & (1 << 13)) && !READ_ONCE(fx_rear_ovr_on));
	if (on != fx_spk_on) {
		ct20k2_speakers(fx.atc->hw, on);
		dev_info(fx.atc->card->dev, "X-Fi 20K2: front headphones %s, speakers %s\n",
			 d & (1 << 13) ? "out" : "in", on ? "on" : "muted");
		fx_spk_on = on;
	}
	plug = (d & (1 << 8)) ? 0 : 1;		/* the front mic's jack (input 8, low = plugged) */
	fj = READ_ONCE(w2_front_mic_sense) ? plug : 1;	/* its gain follows (sense off: never muted) */
	if (fj != fx_front_jack || plug != fx_front_plug) {
		mutex_lock(&fx.lock);
		fx_front_plug = plug;
		if (fj != fx_front_jack) {
			fx_front_jack = fj;
			if (fx.live && fx_mic_ok && fx_front_on)
				front_gain();
		}
		mutex_unlock(&fx.lock);
		if (READ_ONCE(w2_front_mic_sense))
			dev_info(fx.atc->card->dev, "X-Fi 20K2: front mic jack %s\n", plug ? "in use" : "empty (front mic muted)");
		else
			dev_info(fx.atc->card->dev, "X-Fi 20K2: front mic jack %s (sense off: never muted, Auto = rear)\n",
				 plug ? "in use" : "empty");
	}
	rj = (d & (1 << 7)) ? 1 : 0;		/* the rear mic/line jack (input 7, HIGH = plugged): logged only */
	if (rj != fx_rear_jack) {
		fx_rear_jack = rj;
		dev_info(fx.atc->card->dev, "X-Fi 20K2: rear mic jack %s\n", rj ? "in use" : "empty");
	}
	jack_auto();
	queue_delayed_work(CT_SYSTEM_WQ, &jack_work, msecs_to_jiffies(FX_JACK_MS));
}

static int mute_get(struct snd_kcontrol *kc, struct snd_ctl_elem_value *uv)
{
	uv->value.integer.value[0] = READ_ONCE(fx_auto_mute);
	return 0;
}

static int mute_put(struct snd_kcontrol *kc, struct snd_ctl_elem_value *uv)
{
	bool v = !!uv->value.integer.value[0];

	if (v == READ_ONCE(fx_auto_mute))
		return 0;
	WRITE_ONCE(fx_auto_mute, v);
	if (fx.atc && !READ_ONCE(fx.gone) && READ_ONCE(fx.live))
		mod_delayed_work(CT_SYSTEM_WQ, &jack_work, 0);
	return 1;
}

/* (Codex review 2026-12-19) the put and both delayed works decide and apply under this: an 'on' already running can no
 * longer switch the speakers back on (or the front off) after the other port's write */
static DEFINE_MUTEX(fx_ovr_lock);

static void ovr_fn(struct work_struct *w)
{
	guard(mutex)(&fx_ovr_lock);
	if (!READ_ONCE(fx_rear_ovr) || READ_ONCE(fx_rear_ovr_on))
		return;
	WRITE_ONCE(fx_rear_ovr_on, true);
	if (fx.atc && !READ_ONCE(fx.gone) && READ_ONCE(fx.live))
		mod_delayed_work(CT_SYSTEM_WQ, &jack_work, 0);
}
static DECLARE_DELAYED_WORK(ovr_work, ovr_fn);

static void front_on_fn(struct work_struct *w)
{
	guard(mutex)(&fx_ovr_lock);
	if (READ_ONCE(fx_rear_ovr) || !READ_ONCE(fx_front_off))
		return;
	WRITE_ONCE(fx_front_off, false);
	if (fx.atc && !READ_ONCE(fx.gone) && READ_ONCE(fx.live))
		mod_delayed_work(CT_SYSTEM_WQ, &jack_work, 0);
}
static DECLARE_DELAYED_WORK(front_on_work, front_on_fn);

/* the poll now, waited for, then the output's mute time: the next port's volume comes after it */
static void ovr_apply_now(void)
{
	int spk = fx_spk_on, fhp = fx_fhp_on;

	if (!fx.atc || READ_ONCE(fx.gone) || !READ_ONCE(fx.live))
		return;
	mod_delayed_work(CT_SYSTEM_WQ, &jack_work, 0);
	flush_delayed_work(&jack_work);
	if ((spk == 1 && fx_spk_on == 0) || (fhp == 1 && fx_fhp_on == 0))	/* only when an output just went off */
		msleep(FX_OVR_SETTLE_MS);
}

static int ovr_get(struct snd_kcontrol *kc, struct snd_ctl_elem_value *uv)
{
	uv->value.integer.value[0] = READ_ONCE(fx_rear_ovr);
	return 0;
}

static int ovr_put(struct snd_kcontrol *kc, struct snd_ctl_elem_value *uv)
{
	bool v = !!uv->value.integer.value[0];

	/* 'on' only while the DSP is live (alsactl's restore at card-add; the autostart writes it off after its own restore) */
	guard(mutex)(&fx_ovr_lock);	/* (a running ovr_fn / front_on_fn finishes first, then re-checks fx_rear_ovr) */
	if (v == READ_ONCE(fx_rear_ovr) || (v && (!fx.atc || READ_ONCE(fx.gone) || !READ_ONCE(fx.live))))
		return 0;
	WRITE_ONCE(fx_rear_ovr, v);
	if (v) {			/* Rear Output: the front panel off now, the speakers after the volume */
		cancel_delayed_work(&front_on_work);
		if (!READ_ONCE(fx_front_off) && fx.atc->hw->model == CTSB0880) {
			WRITE_ONCE(fx_front_off, true);
			ovr_apply_now();
		}
		mod_delayed_work(CT_SYSTEM_WQ, &ovr_work, msecs_to_jiffies(FX_OVR_ON_MS));
		return 1;
	}
	cancel_delayed_work(&ovr_work);	/* Front Headphones: the speakers muted now, the front panel after the volume */
	if (READ_ONCE(fx_rear_ovr_on)) {
		WRITE_ONCE(fx_rear_ovr_on, false);
		ovr_apply_now();
	}
	if (READ_ONCE(fx_front_off))
		mod_delayed_work(CT_SYSTEM_WQ, &front_on_work, msecs_to_jiffies(FX_FRONT_ON_MS));
	return 1;
}

static const struct snd_kcontrol_new fx_ovr_ctl = {
	.iface = SNDRV_CTL_ELEM_IFACE_MIXER,
	.name = "DSP Rear Override Playback Switch",
	.info = snd_ctl_boolean_mono_info,
	.get = ovr_get,
	.put = ovr_put,
};

static const struct snd_kcontrol_new fx_mute_ctl = {
	.iface = SNDRV_CTL_ELEM_IFACE_MIXER,
	.name = "DSP Auto Mute Speakers Playback Switch",
	.info = snd_ctl_boolean_mono_info,
	.get = mute_get,
	.put = mute_put,
};

static const DECLARE_TLV_DB_SCALE(fx_boost_tlv, 0, 100, 0);
/* "DSP Line-In Capture Switch" / "... Volume" (the Line-In block above): one alsamixer element "DSP Line-In", capture view */
static int line_get(struct snd_kcontrol *kc, struct snd_ctl_elem_value *uv)
{
	uv->value.integer.value[0] = READ_ONCE(fx_line_want);
	return 0;
}

/* Shared by the ALSA enum and the compatibility switch; fx.lock held. */
static int line_request(bool on)
{
	if (fx.gone)
		return -ENODEV;
	if (on && fx.live && (!fx_mic_ok || !fx_rec_ok))
		return -EBUSY;
	if (on && spdif_selected()) {
		WRITE_ONCE(fx_spdif_resume, false);
		spdif_rx_stop(true);
		spdif_notify();
	}
	if (on == fx_line_want)
		return 0;
	WRITE_ONCE(fx_line_want, on);
	if (fx.live && fx_mic_ok && fx_rec_ok)
		line_set(on);
	return 1;
}

static int line_put(struct snd_kcontrol *kc, struct snd_ctl_elem_value *uv)
{
	int e;

	if (!fx.atc)
		return -ENODEV;
	mutex_lock(&fx.lock);
	e = line_request(!!uv->value.integer.value[0]);
	if (e > 0) {
		const struct fx_ctl *c = find(FX_REC_SOURCE);

		if (c && c->kctl)
			snd_ctl_notify(fx.atc->card, SNDRV_CTL_EVENT_MASK_VALUE, &c->kctl->id);
	}
	mutex_unlock(&fx.lock);
	return e;
}

static const struct snd_kcontrol_new fx_line_ctl = {
	.iface = SNDRV_CTL_ELEM_IFACE_MIXER,
	.name = "DSP Line-In Capture Switch",
	.info = snd_ctl_boolean_mono_info,
	.get = line_get,
	.put = line_put,
};

static int spdif_get(struct snd_kcontrol *kc, struct snd_ctl_elem_value *uv)
{
	uv->value.integer.value[0] = READ_ONCE(fx_spdif_at) || READ_ONCE(fx_spdif_resume);
	return 0;
}

/* the input itself, on; fx.lock held */
static int spdif_on(void)
{
	int e;

	if (!fx.live || fx.gone || !fx_stream_ready || !fx_spdif.input || !fx_rec_ok || !fx_mic_ok || fx_tap_test)
		return -EBUSY;
	if (fx_line_want || fx_line_at) {
		e = line_request(false);
		if (e < 0)
			return e;
		if (e > 0)
			line_notify();
	}
	return spdif_rx_start();
}

/* Shared by the enum and compatibility switch; fx.lock held. */
static int spdif_request(bool on)
{
	int e;

	/* Chosen while the DSP is being loaded: remembered as Line-In is, on once it runs (ct_w2fx_stream_started; if it can't be:
	 * ct_w2fx_spdif_settle). Around every sleep the desktop session loses the sound devices for a moment (the NVIDIA driver's
	 * screen switch); PipeWire then sets the card up afresh during the resume's load - first the best port, Mic, which ends the
	 * wish kept by the driver, then the user's. That was refused here: the mic after every sleep (2026-12-23, user's test). */
	if (on && fx_spdif_added && !fx.gone && !(fx.live && fx_stream_ready)) {
		if (fx_spdif_resume)
			return 0;
		if (fx_line_want && line_request(false) > 0)
			line_notify();
		WRITE_ONCE(fx_spdif_resume, true);
		return 1;
	}
	if (on == fx_spdif_at)
		return 0;
	if (on) {
		bool was = spdif_selected();

		e = spdif_on();
		/* not started: still chosen, and silent, not the mic. The put says 'changed', no error: the source IS another one now
		 * (Codex recheck R3: an error, and the desktop kept showing the old input, which recorded nothing any more) */
		WRITE_ONCE(fx_spdif_resume, e && !fx.gone && fx_spdif_added);
		if (e) {
			if (!fx_spdif_resume)
				return e;
			dev_warn(fx.atc->card->dev, "X-Fi 20K2: S/PDIF capture did not start (%d) - recording silence until an input is picked\n", e);
			return !was;
		}
	} else {
		if (!fx.live || fx.gone)
			return -EBUSY;
		spdif_rx_stop(true);
	}
	if (find(FX_EAX_REC))
		eax_route();
	return 1;
}

static int spdif_put(struct snd_kcontrol *kc, struct snd_ctl_elem_value *uv)
{
	bool on = !!uv->value.integer.value[0];
	int e;

	if (!fx.atc)
		return -ENODEV;
	mutex_lock(&fx.lock);
	if (fx_spdif_resume && !on) {		/* chosen but not running: off = it doesn't come back */
		e = 1;
		WRITE_ONCE(fx_spdif_resume, false);
	} else
		e = spdif_request(on);
	if (e > 0)
		rec_source_notify(SNDRV_CTL_EVENT_MASK_VALUE);
	mutex_unlock(&fx.lock);
	return e;
}

static const struct snd_kcontrol_new fx_spdif_ctl = {
	/* Compatibility / boot reset only: the capture enum is the mixer UI. */
	.iface = SNDRV_CTL_ELEM_IFACE_CARD,
	.name = "DSP S/PDIF Capture Switch",
	.info = snd_ctl_boolean_mono_info,
	.get = spdif_get,
	.put = spdif_put,
};

static int linevol_info(struct snd_kcontrol *kc, struct snd_ctl_elem_info *ui)
{
	ui->type = SNDRV_CTL_ELEM_TYPE_INTEGER;
	ui->count = 1;
	ui->value.integer.min = FX_LINE_DB_MIN;
	ui->value.integer.max = FX_LINE_DB_MAX;
	return 0;
}

static int linevol_get(struct snd_kcontrol *kc, struct snd_ctl_elem_value *uv)
{
	uv->value.integer.value[0] = READ_ONCE(fx_line_db);
	return 0;
}

static int linevol_put(struct snd_kcontrol *kc, struct snd_ctl_elem_value *uv)
{
	long db = uv->value.integer.value[0];
	int e = 1;

	if (db < FX_LINE_DB_MIN || db > FX_LINE_DB_MAX)
		return -EINVAL;
	if (!fx.atc)
		return -ENODEV;
	mutex_lock(&fx.lock);
	if (db == fx_line_db)
		e = 0;
	else {
		WRITE_ONCE(fx_line_db, db);
		if (fx_line_at && !fx.gone)
			ct20k2_adc_input(fx.atc->hw, true, db);
	}
	mutex_unlock(&fx.lock);
	return e;
}

static const struct snd_kcontrol_new fx_linevol_ctl = {
	.iface = SNDRV_CTL_ELEM_IFACE_MIXER,
	.name = "DSP Line-In Capture Volume",
	.access = SNDRV_CTL_ELEM_ACCESS_READWRITE | SNDRV_CTL_ELEM_ACCESS_TLV_READ,
	.info = linevol_info,
	.get = linevol_get,
	.put = linevol_put,
	.tlv = { .p = fx_line_tlv },
};

/* the two Line-In controls, both or neither: PipeWire's Line In port needs the switch, the tray's row the level. Codex recheck
 * 77301A6E #3: the switch went first and counted as done, so a failed level left the port without its level for good. Now the
 * level first, the switch second (the port only once both are there); a failed switch takes the level out again and the next load
 * tries both. Not under fx.lock (snd_ctl_remove_id takes the controls lock). Returns how many were added. */
static unsigned int line_register(void)
{
	struct snd_kcontrol *k = snd_ctl_new1(&fx_linevol_ctl, NULL), *s;
	struct snd_ctl_elem_id id;

	if (!k || snd_ctl_add(fx.atc->card, k)) {	/* (snd_ctl_add frees it on failure) */
		dev_warn(fx.atc->card->dev, "X-Fi 20K2: the Line-In level control could not be added - no Line-In until the next load\n");
		return 0;
	}
	id = k->id;
	s = snd_ctl_new1(&fx_line_ctl, NULL);
	if (!s || snd_ctl_add(fx.atc->card, s)) {
		snd_ctl_remove_id(fx.atc->card, &id);
		dev_warn(fx.atc->card->dev, "X-Fi 20K2: the Line-In switch could not be added - no Line-In until the next load\n");
		return 0;
	}
	mutex_lock(&fx.lock);
	fx_line_kctl = s;
	fx_line_added = true;
	{
		const struct fx_ctl *c = find(FX_REC_SOURCE);

		if (c && c->kctl)
			snd_ctl_notify(fx.atc->card, SNDRV_CTL_EVENT_MASK_INFO | SNDRV_CTL_EVENT_MASK_VALUE,
				       &c->kctl->id);
	}
	mutex_unlock(&fx.lock);
	return 2;
}

static const struct snd_kcontrol_new fx_boost_ctl = {
	.iface = SNDRV_CTL_ELEM_IFACE_MIXER,
	.name = "DSP Mic Boost Capture Volume",
	.access = SNDRV_CTL_ELEM_ACCESS_READWRITE | SNDRV_CTL_ELEM_ACCESS_TLV_READ,
	.info = boost_info,
	.get = boost_get,
	.put = boost_put,
	.tlv = { .p = fx_boost_tlv },
};
static bool fx_boost_added;

/* "DSP Bass Boost Cutoff" (2026-11-30, ct_winmode.c wm_bass_cutoff_*): in Hz; walks like a Windows drag while Bass Boost is
 * on, waits for 'on' otherwise. Registered with the first firmware whose Bass Boost fits the formula; kept across mode
 * switches (a firmware without it: the value waits) */
static int cutoff_info(struct snd_kcontrol *kc, struct snd_ctl_elem_info *ui)
{
	ui->type = SNDRV_CTL_ELEM_TYPE_INTEGER;
	ui->count = 1;
	ui->value.integer.min = FX_BASS_FC_MIN;
	ui->value.integer.max = FX_BASS_FC_MAX;
	return 0;
}

static int cutoff_get(struct snd_kcontrol *kc, struct snd_ctl_elem_value *uv)
{
	uv->value.integer.value[0] = READ_ONCE(bass_fc_want);
	return 0;
}

static int cutoff_put(struct snd_kcontrol *kc, struct snd_ctl_elem_value *uv)
{
	long fc = uv->value.integer.value[0];

	if (fc < FX_BASS_FC_MIN || fc > FX_BASS_FC_MAX)
		return -EINVAL;
	if (fc == READ_ONCE(bass_fc_want))
		return 0;
	WRITE_ONCE(bass_fc_want, fc);
	if (READ_ONCE(fx.live))
		schedule_delayed_work(&bass_work, 0);	/* it takes fx.lock and steps while Bass Boost is on */
	return 1;
}

static const struct snd_kcontrol_new fx_cutoff_ctl = {
	.iface = SNDRV_CTL_ELEM_IFACE_MIXER,
	.name = "DSP Bass Boost Cutoff Playback Volume",
	.info = cutoff_info,
	.get = cutoff_get,
	.put = cutoff_put,
};
static bool fx_cutoff_added;

/* "DSP SVM Strength" (ct_svm.h): 0..150 %, at once while SVM is on, else with its next 'on'. Registered with the first
 * firmware whose SVM is the measured one; kept across mode switches */
static int svm_info(struct snd_kcontrol *kc, struct snd_ctl_elem_info *ui)
{
	ui->type = SNDRV_CTL_ELEM_TYPE_INTEGER;
	ui->count = 1;
	ui->value.integer.min = 0;
	ui->value.integer.max = CT_SVM_STRENGTH_MAX;
	return 0;
}

static int svm_get(struct snd_kcontrol *kc, struct snd_ctl_elem_value *uv)
{
	uv->value.integer.value[0] = READ_ONCE(svm_want);
	return 0;
}

static int svm_put(struct snd_kcontrol *kc, struct snd_ctl_elem_value *uv)
{
	long s = uv->value.integer.value[0];
	int r = 0;

	if (s < 0)
		return -EINVAL;
	s = min_t(long, s, CT_SVM_STRENGTH_MAX);	/* a saved 101..150 (the slider went to 150 until 2026-12-01): 100 */
	mutex_lock(&fx.lock);
	if (s != svm_want) {
		WRITE_ONCE(svm_want, s);
		if (fx.live && !fx.mismatch && svm_pg && on(CT_SVM_SWITCH))
			svm_strength_write();
		r = 1;
	}
	mutex_unlock(&fx.lock);
	return r;
}

static const struct snd_kcontrol_new fx_svm_ctl = {
	.iface = SNDRV_CTL_ELEM_IFACE_MIXER,
	.name = CT_SVM_STRENGTH,
	.info = svm_info,
	.get = svm_get,
	.put = svm_put,
};
static bool fx_svm_added;

/* "DSP SVM Scout Mode" (ct_svm.h): strength 150 + the fast release while SVM is on; registered with the strength */
static int scout_get(struct snd_kcontrol *kc, struct snd_ctl_elem_value *uv)
{
	uv->value.integer.value[0] = READ_ONCE(svm_scout);
	return 0;
}

static int scout_put(struct snd_kcontrol *kc, struct snd_ctl_elem_value *uv)
{
	bool s = !!uv->value.integer.value[0];
	int r = 0;

	mutex_lock(&fx.lock);
	if (s != svm_scout) {
		WRITE_ONCE(svm_scout, s);
		if (fx.live && !fx.mismatch && svm_pg && on(CT_SVM_SWITCH))
			svm_strength_write();
		r = 1;
	}
	mutex_unlock(&fx.lock);
	return r;
}

static const struct snd_kcontrol_new fx_scout_ctl = {
	.iface = SNDRV_CTL_ELEM_IFACE_MIXER,
	.name = CT_SVM_SCOUT,
	.info = snd_ctl_boolean_mono_info,
	.get = scout_get,
	.put = scout_put,
};
static bool fx_scout_added;

/* "DSP Mic Monitor Playback Volume" (ct_micmon.h): -40..0 dB as Windows' slider, at once while the monitor is on, else with
 * its next 'on'. Registered with the first firmware whose Mic Monitor is the known one; kept across mode switches */
static const DECLARE_TLV_DB_SCALE(fx_mm_tlv, CT_MICMON_TLV_MIN, 50, 0);

static int mm_info(struct snd_kcontrol *kc, struct snd_ctl_elem_info *ui)
{
	ui->type = SNDRV_CTL_ELEM_TYPE_INTEGER;
	ui->count = 1;
	ui->value.integer.min = 0;
	ui->value.integer.max = CT_MICMON_MAX;
	return 0;
}

static int mm_get(struct snd_kcontrol *kc, struct snd_ctl_elem_value *uv)
{
	uv->value.integer.value[0] = READ_ONCE(mm_want);
	return 0;
}

static int mm_put(struct snd_kcontrol *kc, struct snd_ctl_elem_value *uv)
{
	long v = uv->value.integer.value[0];
	int r = 0;

	if (v < 0 || v > CT_MICMON_MAX)
		return -EINVAL;
	mutex_lock(&fx.lock);
	if (v != mm_want) {
		WRITE_ONCE(mm_want, v);
		if (fx.live && !fx.mismatch && mm_fit && on(FX_MONITOR)) {
			mm_level_write();
			voice_mon_level();		/* a voice effect on Mic Monitor follows it too */
		}
		r = 1;
	}
	mutex_unlock(&fx.lock);
	return r;
}

static const struct snd_kcontrol_new fx_mm_ctl = {
	.iface = SNDRV_CTL_ELEM_IFACE_MIXER,
	.access = SNDRV_CTL_ELEM_ACCESS_READWRITE | SNDRV_CTL_ELEM_ACCESS_TLV_READ,
	.name = CT_MICMON_LEVEL,
	.info = mm_info,
	.get = mm_get,
	.put = mm_put,
	.tlv = { .p = fx_mm_tlv },
};
static bool fx_mm_added;

/* ---- "DSP Voice Chain" (2026-12-02): the voice effects in a row - 4 integers, FX_VOICE's states, 0 = end; hidden (CARD), the
 * tray's chain editor writes it. A chain of one is "DSP Voice Effect" (kept in step both ways). Each effect once (its settings
 * controls are its own), at most one of Pitch/Chorus/Flanger (they share the Chorus' delay line), no gaps; more than one effect
 * only with this firmware's variants (chain_ok). Over 4 heavy effects the DSP would run out of time (TestLoad8): 4 is the cap. */
static bool fx_chain_added;

static bool chain_delay(const char *label)
{
	return !strcmp(label, "Pitch") || !strcmp(label, "Chorus") || !strcmp(label, "Flanger");
}

static int chain_info(struct snd_kcontrol *kc, struct snd_ctl_elem_info *ui)
{
	const struct fx_ctl *v;

	ui->type = SNDRV_CTL_ELEM_TYPE_INTEGER;
	ui->count = FX_CHAIN_MAX;
	ui->value.integer.min = 0;
	mutex_lock(&fx.lock);
	v = fx.gone ? NULL : find(FX_VOICE);
	ui->value.integer.max = v && v->n_states ? v->n_states - 1 : 0;
	mutex_unlock(&fx.lock);
	return 0;
}

static int chain_get(struct snd_kcontrol *kc, struct snd_ctl_elem_value *uv)
{
	mutex_lock(&fx.lock);
	for (int k = 0; k < FX_CHAIN_MAX; k++)
		uv->value.integer.value[k] = chain_want[k];
	mutex_unlock(&fx.lock);
	return 0;
}

static int chain_put(struct snd_kcontrol *kc, struct snd_ctl_elem_value *uv)
{
	unsigned int e[FX_CHAIN_MAX] = { 0 }, n, delay = 0, first;
	struct snd_ctl_elem_id id;
	bool note = false;
	struct fx_ctl *v;
	int r = -EINVAL;

	mutex_lock(&fx.lock);
	v = fx.gone ? NULL : find(FX_VOICE);
	if (!v)
		goto out;
	for (int k = 0; k < FX_CHAIN_MAX; k++) {
		long x = uv->value.integer.value[k];

		if (x < 0 || x >= (long)v->n_states)
			goto out;
		e[k] = x;
	}
	for (n = 0; n < FX_CHAIN_MAX && e[n]; n++) {
		for (unsigned int j = 0; j < n; j++)
			if (e[j] == e[n])
				goto out;		/* each effect once */
		if (chain_delay(v->st[e[n]].label) && delay++)
			goto out;			/* one delay line */
	}
	for (unsigned int k = n; k < FX_CHAIN_MAX; k++)
		if (e[k])
			goto out;			/* no gaps */
	if (n > 1 && !chain_ok)
		goto out;
	r = 0;
	if (!memcmp(e, chain_want, sizeof(e)) && (voice_ok || !fx.live))
		goto out;			/* (after a failed change the same request tries again) */
	first = v->want;
	if (fx.live && !fx.mismatch)
		r = voice_set(e, n);		/* an error leaves chain_want and FX_VOICE's want at what runs */
	if (!r) {			/* (no DSP: the next load applies it) */
		memcpy(chain_want, e, sizeof(e));
		v->want = e[0];
		r = 1;
	}
	if (v->want != first && v->kctl) {
		note = true;
		id = v->kctl->id;
	}
out:
	mutex_unlock(&fx.lock);
	if (note)
		snd_ctl_notify(fx.atc->card, SNDRV_CTL_EVENT_MASK_VALUE, &id);
	return r;
}

static const struct snd_kcontrol_new fx_chain_ctl = {
	.iface = SNDRV_CTL_ELEM_IFACE_CARD,
	.name = FX_VOICE_CHAIN,
	.info = chain_info,
	.get = chain_get,
	.put = chain_put,
};

/* ---- parse / lifecycle ----------------------------------------------------------------------------------------- */
static void free_states(struct fx_ctl *c)
{
	if (!c->st)
		return;
	for (u32 k = 0; k < c->n_states; k++)
		kfree(c->st[k].ops);
	kfree(c->st);
	c->st = NULL;
}

static void free_ctl(struct fx_ctl *c)
{
	free_states(c);
	kfree(c->raw_val);
	c->raw_val = NULL;
}

/* parse into t[]; 0 or -errno */
static int parse(const u8 *d, size_t size, size_t off, u32 count, struct fx_ctl *t, unsigned int *nt)
{
	*nt = 0;
	for (u32 i = 0; i < count && i < FX_MAX_CTL; i++) {
		struct fx_ctl *c = &t[i];
		u32 w;

		if (off + 48 > size)
			return -EINVAL;
		memcpy(c->name, d + off, 43);
		c->name[43] = 0;
		w = get_unaligned_le32(d + off + 44);
		off += 48;
		c->slider = w & FX_SLIDER;
		c->def = (w >> 16) & 0x7FFF;
		c->n_states = w & 0xFFFF;
		if (!c->n_states || c->n_states > (c->slider ? FX_MAX_STATES : FX_MAX_ENUM) || c->def >= c->n_states)
			return -EINVAL;
		c->want = c->at = c->def;
		c->st = kcalloc(c->n_states, sizeof(*c->st), GFP_KERNEL);
		*nt = i + 1;
		if (!c->st)
			return -ENOMEM;
		for (u32 k = 0; k < c->n_states; k++) {
			struct fx_state *st = &c->st[k];

			if (off + 20 > size)
				return -EINVAL;
			memcpy(st->label, d + off, 15);
			st->label[15] = 0;
			st->n = get_unaligned_le32(d + off + 16) & ~FX_RESTORE;
			off += 20;
			if (off + 8ULL * st->n > size)
				return -EINVAL;
			st->ops = kmemdup(d + off, 8 * st->n, GFP_KERNEL);
			if (st->n && !st->ops)
				return -ENOMEM;
			for (u32 j = 0; j < 2 * st->n; j++)
				st->ops[j] = le32_to_cpu((__force __le32)st->ops[j]);
			for (u32 j = 0; j < st->n; j++)
				if (!ct_fw_ctl_op_ok(st->ops[2 * j], true))
					return -EINVAL;		/* (every state, not only RAW - before the takeover: Codex recheck 01ED0EB1) */
			off += 8 * st->n;
		}
		c->boolean = !c->slider && c->n_states == 2 && !strcmp(c->st[0].label, "off") && !strcmp(c->st[1].label, "on");
		c->raw = c->slider && c->n_states == 1;
		if (c->raw) {
			struct fx_state *st = &c->st[0];

			if (!st->n || st->n > FX_RAW_MAX)
				return -EINVAL;
			for (u32 j = 0; j < st->n; j++)
				if (!op_write(st->ops, j) || !raw_addr_ok(op_addr(st->ops, j)))
					return -EINVAL;
			c->raw_val = kcalloc(st->n, sizeof(u32), GFP_KERNEL);
			if (!c->raw_val)
				return -ENOMEM;
			for (u32 j = 0; j < st->n; j++)
				c->raw_val[j] = st->ops[2 * j + 1];
		}
	}
	return 0;
}

void ct_w2fx_offline(bool dead)
{
	if (!fx.atc)
		return;
	mutex_lock(&fx.lock);
	if (dead) {
		fx_spdif_at = fx_spdif_tx_at = false;
		WRITE_ONCE(fx_spdif_idle, false);
		rec_mic_publish();
	} else
		spdif_stop(false);
	fx.live = false;
	fx_stream_ready = false;
	fx_rx5_route = false;			/* the load rewrites the routing; io_quiet switches receiver 5 off */
	fx_line_at = false;			/* (the ADC may stay on the line: fx_line_adc, the next load decides) */
	WRITE_ONCE(fx_route_in, false);
	mutex_unlock(&fx.lock);
	ct_legacy_controls(fx.atc->card, true);	/* (re)load, halt, suspend: the original mixer active again until a load ends */
	cancel_delayed_work_sync(&bass_work);
	cancel_delayed_work_sync(&jack_work);
	jack_in_unknown();
	cancel_delayed_work_sync(&xover_work);
	cancel_work_sync(&surround_work);
	cancel_work_sync(&capture_work);
}

/* before a sleep (ct_wm20k2_suspend): S/PDIF stays chosen, the next load starts it again (none after this sleep: silent till then) */
void ct_w2fx_suspend(void)
{
	if (!fx.atc)
		return;
	mutex_lock(&fx.lock);
	if (fx_spdif_at)
		WRITE_ONCE(fx_spdif_resume, true);
	mutex_unlock(&fx.lock);
	ct_w2fx_offline(false);
}

/* the load after a sleep is over (or did not start) and S/PDIF is not back: say so. It stays chosen and silent (fx_spdif_resume) */
void ct_w2fx_spdif_settle(void)
{
	if (!fx.atc)
		return;
	mutex_lock(&fx.lock);
	if (fx_spdif_resume && !(fx.live && fx_stream_ready))	/* (else spdif_request said it) */
		dev_warn(fx.atc->card->dev, "X-Fi 20K2: no DSP, so no S/PDIF capture: recording silence until it runs or an input is picked\n");
	mutex_unlock(&fx.lock);
}

/* ct_w2rec.c (softirq): the DSP records again after a sleep but S/PDIF is not on yet - silence, never the mic instead */
bool ct_w2fx_rec_hold(void)
{
	return READ_ONCE(fx_spdif_resume);
}

/*
 * After a successful load: the firmware's controls (at d + off, count of them). The first time they are registered; later
 * loads must bring the same controls (names, state counts), whose data then replaces the old. Then the values chosen
 * so far are written (the load left every control in its start state).
 */
/* two states write the same addresses in the same order (RAW carry-over: values are positional, Codex recheck B7) */
static bool same_addrs(const struct fx_state *a, const struct fx_state *b)
{
	if (a->n != b->n)
		return false;
	for (u32 k = 0; k < a->n; k++)
		if (op_addr(a->ops, k) != op_addr(b->ops, k))
			return false;
	return true;
}

/* an enum's states mean the same (its labels), sliders: the same count */
static bool same_labels(const struct fx_ctl *a, const struct fx_ctl *b)
{
	if (a->slider || !a->st || !b->st)
		return true;
	for (u32 k = 0; k < a->n_states; k++)
		if (strcmp(a->st[k].label, b->st[k].label))
			return false;
	return true;
}

/* the control table parses (ct_wm20k2.c, before it takes the chip over): 0 or -errno */
int ct_w2fx_validate(const u8 *d, size_t size, size_t off, u32 count)
{
	struct fx_ctl *t = kcalloc(FX_MAX_CTL, sizeof(*t), GFP_KERNEL);
	unsigned int nt = 0;
	int e;

	if (!t)
		return -ENOMEM;
	if (count > FX_MAX_CTL) {		/* parse() would silently drop the rest (Codex final B4) */
		kfree(t);
		return -E2BIG;
	}
	e = parse(d, size, off, count, t, &nt);
	if (!e) {
		/* the desktop's volume IS this control (PipeWire's X-Fi DSP profile): a table without it is refused before the
		 * takeover (Codex recheck 01ED0EB1 'required mixer controls') */
		e = -ENOENT;
		for (unsigned int i = 0; i < nt; i++)
			if (!strcmp(t[i].name, FX_MASTER) && t[i].slider && !t[i].raw)
				e = 0;
	}
	for (unsigned int i = 0; i < FX_MAX_CTL; i++)
		free_ctl(&t[i]);
	kfree(t);
	return e;
}

/* test only (Codex recheck 01ED0EB1: 'test with master registration failing after another control has registered'): the
 * master's registration fails with -EIO as if snd_ctl_add had refused it. 0 = normal */
static bool w2_test_fail_master;
module_param(w2_test_fail_master, bool, 0644);
MODULE_PARM_DESC(w2_test_fail_master, "20K2 test: DSP Master's registration fails (the load then stops, 'not started')");

int ct_w2fx_loaded(const u8 *d, size_t size, size_t off, u32 count)
{
	static struct fx_ctl t[FX_MAX_CTL];
	unsigned int nt, added = 0;
	int e, master_err = 0;

	if (!fx.atc)
		return 0;
	memset(t, 0, sizeof(t));
	e = parse(d, size, off, count, t, &nt);
	mutex_lock(&fx.lock);
	if (e) {
		dev_warn(fx.atc->card->dev, "X-Fi 20K2 effects: the firmware's controls are damaged (%d) - none\n", e);
		for (unsigned int i = 0; i < nt; i++)
			free_ctl(&t[i]);
		mutex_unlock(&fx.lock);
		return e;		/* the loader fails the load (Codex final B4: was 'stream on' without effects) */
	}
	if (fx.n) {
		bool same = nt == fx.n;

		for (unsigned int i = 0; same && i < nt; i++)
			same = !strcmp(t[i].name, fx.c[i].name) && t[i].n_states == fx.c[i].n_states &&
			       t[i].slider == fx.c[i].slider;
		if (same) {
			for (unsigned int i = 0; i < nt; i++) {
				if (!fx.c[i].raw && !same_labels(&fx.c[i], &t[i]))
					fx.c[i].want = t[i].def;	/* an enum of another meaning: its default (Codex recheck B7) */
				if (fx.c[i].raw && fx.c[i].st && t[i].st && !same_addrs(&fx.c[i].st[0], &t[i].st[0])) {
					kfree(fx.c[i].raw_val);		/* another layout: the user's old values don't fit */
					fx.c[i].raw_val = t[i].raw_val;
					t[i].raw_val = NULL;
					fx.c[i].raw_set = false;
				}
				free_states(&fx.c[i]);
				fx.c[i].st = t[i].st;
				fx.c[i].def = t[i].def;
				fx.c[i].at = t[i].def;
				t[i].st = NULL;
			}
			for (unsigned int i = 0; i < nt; i++)
				free_ctl(&t[i]);	/* (raw_val: the registered control keeps the user's values) */
		} else {
			/*
			 * Another mode's firmware (2026-11-29, mode switch without unloading): its own control set. The old ALSA
			 * controls go first (snd_ctl_remove_id takes the controls lock itself; fx.lock is not held, as the
			 * controls' callbacks take it), then the new table; values carry over where a control of the same name
			 * and kind exists in both.
			 */
			static struct snd_ctl_elem_id ids[FX_MAX_CTL];
			unsigned int nid = 0, kept = 0;

			for (unsigned int i = 0; i < fx.n; i++)
				if (fx.c[i].kctl)
					ids[nid++] = fx.c[i].kctl->id;
			mutex_unlock(&fx.lock);
			for (unsigned int i = 0; i < nid; i++)
				snd_ctl_remove_id(fx.atc->card, &ids[i]);
			mutex_lock(&fx.lock);
			for (unsigned int j = 0; j < nt; j++)
				for (unsigned int i = 0; i < fx.n; i++) {
					const struct fx_ctl *o = &fx.c[i];

					bool labels = true;

					if (strcmp(t[j].name, o->name) || t[j].n_states != o->n_states || t[j].slider != o->slider)
						continue;
					for (u32 k = 0; !t[j].slider && o->st && t[j].st && k < t[j].n_states; k++)
						labels = labels && !strcmp(t[j].st[k].label, o->st[k].label);
					if (!labels)
						break;		/* an enum of another meaning: its default */
					t[j].want = o->want;
					if (t[j].raw && o->raw_set && o->raw_val && o->st && t[j].st && same_addrs(&t[j].st[0], &o->st[0])) {
						memcpy(t[j].raw_val, o->raw_val, t[j].st[0].n * sizeof(u32));
						t[j].raw_set = true;
					}
					kept++;
					break;
				}
			for (unsigned int i = 0; i < fx.n; i++)
				free_ctl(&fx.c[i]);
			memcpy(fx.c, t, sizeof(fx.c));
			fx.n = nt;
			dev_info(fx.atc->card->dev, "X-Fi 20K2 effects: another mode's firmware - %u controls replace %u (%u values kept)\n",
				 nt, nid, kept);
		}
		fx.mismatch = false;
	} else {
		memcpy(fx.c, t, sizeof(fx.c));
		fx.n = nt;
		fx.mismatch = false;
	}
	/* the mic layout with the table, before 'live' (Codex B8: published after it, a put in between used the old graph's data) */
	fx_mic_ok = fx.atc->hw->model == CTSB0880 && mic_layout_ok(d, off);
	fx_spdif = (struct ct_spdif_layout){ };
	if (winmode_spdif && fx.atc->hw->model == CTSB0880)
		ct_spdif_check(&fx_spdif, d, off, true, 2);
	fx_tap_test = 0;				/* the load wrote the 'Mic' AMOPs back */
	fx_line_at = false;				/* ... and selected the mic ADC (a frozen driver's load can't: fx_line_adc) */
	fx.live = !fx.mismatch;
	if (fx.live) {
		/* the values chosen before (a reload, or set while no DSP ran); Bass Boost level only via its switch */
		struct fx_ctl *bl = find(FX_BASS_LEVEL), *v = find(FX_VOICE);
		static const int rt[5] = { 0, 1, 0, 0, 1 };	/* the start's routing: Chorus' returns open (it is silent) */

		voice_fed = false;			/* the start: the plain voice into the reverb, the reverb not heard */
		eax_feed_at = 1;
		eax_hear_at = 0;
		bass_check(bl);				/* this firmware's Bass Boost: computed (and the cutoff) or recorded */
		bass_fc_at = FX_BASS_FC_DEF;		/* the load's coefficients are the 100 Hz ones */
		svm_check(find(CT_SVM_SWITCH));		/* this firmware's SVM: the strength works, or Creative's words only */
		mm_check(find(FX_MONITOR));		/* this firmware's Mic Monitor: the level works, or on/off only */
		voice_at = 0;				/* the start: Creative's Chorus task, nothing on its input */
		voice_n = v ? voice_pcs(v, 0, voice_task) : 0;
		memset(chain_at, 0, sizeof(chain_at));
		voice_ok = true;			/* the load's own state: Creative's Chorus task */
		chain_check();				/* this firmware's chain variants */
		if (!chain_ok)				/* (another firmware: its first effect alone) */
			memset(chain_want + 1, 0, sizeof(chain_want) - sizeof(*chain_want));
		memcpy(voice_rt, rt, sizeof(rt));
		spk_at = 0;				/* the start's spatializer (Headphones) */
		{
			struct fx_ctl *x = find(FX_XOVER);

			if (x)
				x->at = 0;		/* the start's crossover filters are pass-through, ~10 Hz */
		}
		br_bypassed = true;
		surr_at = 0;				/* the start's input route: stereo */
		WRITE_ONCE(fx_route_in, find(FX_ROUTE_IN) != NULL);
		if (READ_ONCE(surr_want))
			schedule_work(&surround_work);
		for (unsigned int i = 0; i < fx.n; i++) {
			struct fx_ctl *c = &fx.c[i];

			/* registered, or about to be (a mode switch's new table registers below; Codex B7 2026-11-29: the carried
			 * values were shown but never written) - the hidden ones are the driver's own */
			if ((c->registered || wanted(c->name)) && (c->raw ? c->raw_set : c->want != c->def) && c != bl)
				apply(c);
		}
		if (chain_ok && chain_len(chain_want) > 1)	/* the chain chosen before: the loop put its first effect alone */
			voice_set(chain_want, chain_len(chain_want));
		if (bl && on(FX_BASS_SWITCH) && (bl->want != bl->at || (bass_calc && bass_fc_at != READ_ONCE(bass_fc_want)))) {
			bl->at = bl->want;		/* nothing plays yet during a load: straight there */
			if (bass_calc)
				bass_fc_at = READ_ONCE(bass_fc_want);
			bass_level_write(bl);
		}
		if (svm_pg && on(CT_SVM_SWITCH) && (READ_ONCE(svm_want) != CT_SVM_STRENGTH_DEF || READ_ONCE(svm_scout)))
			svm_strength_write();		/* SVM on from the load (the trace's start state): strength / Scout */
		if (find(FX_EAX_REC))
			eax_route();			/* EAX in the recording: the switches' combination */
		rec_mic_publish();			/* the new table's source (the load wrote it; apply() above if it differs) */
		/* Line-In as chosen before: here, not with the front-mic route below - it only switches receiver 5 off */
		if (fx_mic_ok && fx_rec_ok && READ_ONCE(fx_line_want))
			line_set(true);
		/* the front-mic route NOT here: with receiver 5 on before the playback converter starts, the converter never ran
		 * (2026-11-29, every load with Front selected: CTL 0x...ce, CA still) - ct_w2fx_stream_started() applies it */
	}
	line_adc_settle();				/* (in the lock: a Line-In put can't come between) */
	mutex_unlock(&fx.lock);
	if (!fx_boost_added && !snd_ctl_add(fx.atc->card, snd_ctl_new1(&fx_boost_ctl, NULL))) {
		fx_boost_added = true;
		added++;
	}
	if (!fx_cutoff_added && bass_calc && !snd_ctl_add(fx.atc->card, snd_ctl_new1(&fx_cutoff_ctl, NULL))) {
		fx_cutoff_added = true;
		added++;
	}
	if (!fx_svm_added && svm_pg && !snd_ctl_add(fx.atc->card, snd_ctl_new1(&fx_svm_ctl, NULL))) {
		fx_svm_added = true;
		added++;
	}
	if (!fx_scout_added && svm_pg && !snd_ctl_add(fx.atc->card, snd_ctl_new1(&fx_scout_ctl, NULL))) {
		fx_scout_added = true;
		added++;
	}
	if (!fx_chain_added && chain_ok) {
		struct snd_kcontrol *k = snd_ctl_new1(&fx_chain_ctl, NULL);

		if (k && !snd_ctl_add(fx.atc->card, k)) {	/* (snd_ctl_add frees it on failure) */
			fx_chain_kctl = k;
			fx_chain_added = true;
			added++;
		}
	}
	if (!fx_mm_added && mm_fit && !snd_ctl_add(fx.atc->card, snd_ctl_new1(&fx_mm_ctl, NULL))) {
		fx_mm_added = true;
		added++;
	}
	if (fx.atc->hw->model == CTSB0880 && !fx_mic_ok)
		dev_warn(fx.atc->card->dev, "X-Fi 20K2: the firmware's mic inputs are not the expected ones - no front-panel mic\n");
	if (!fx_ttest_added && fx_mic_ok && !snd_ctl_add(fx.atc->card, snd_ctl_new1(&fx_ttest_ctl, NULL))) {
		fx_ttest_added = true;
		added++;
	}
	if (!fx_rtest_added && fx_mic_ok && !snd_ctl_add(fx.atc->card, snd_ctl_new1(&fx_rtest_ctl, NULL))) {
		fx_rtest_added = true;
		added++;
	}
	if (!fx_jack_added && fx_mic_ok && !snd_ctl_add(fx.atc->card, snd_ctl_new1(&fx_jack_ctl, NULL))) {
		fx_jack_added = true;
		added++;
	}
	if (!fx_line_added && fx_mic_ok && fx_rec_ok)
		added += line_register();
	if (!fx_spdif_added && fx_spdif.input && fx_mic_ok && fx_rec_ok) {
		struct snd_kcontrol *k = snd_ctl_new1(&fx_spdif_ctl, NULL);

		if (k && !snd_ctl_add(fx.atc->card, k)) {
			mutex_lock(&fx.lock);
			fx_spdif_kctl = k;
			fx_spdif_added = true;
			rec_source_notify(SNDRV_CTL_EVENT_MASK_INFO | SNDRV_CTL_EVENT_MASK_VALUE);
			mutex_unlock(&fx.lock);
			added++;
		}
	}
	if (!fx_inuse_added && fx_mic_ok) {
		struct snd_kcontrol *k = snd_ctl_new1(&fx_inuse_ctl, NULL);

		if (k && !snd_ctl_add(fx.atc->card, k)) {	/* (snd_ctl_add frees it on failure) */
			WRITE_ONCE(fx_inuse_kctl, k);
			fx_inuse_added = true;
			added++;
		}
	}
	if (fx.atc->hw->model == CTSB0880) {
		if (!fx_mute_added && !snd_ctl_add(fx.atc->card, snd_ctl_new1(&fx_mute_ctl, NULL))) {
			fx_mute_added = true;
			added++;
		}
		fx_spk_on = -1;			/* the load / a resume may have reset GPIO 11: write it again */
		fx_fhp_on = -1;			/* ... and 12 */
		mutex_lock(&fx.lock);
		fx_auto_first = true;		/* Mic Jack Auto: the first poll after a load decides at once */
		fx_auto_seen = -1;
		mutex_unlock(&fx.lock);
		if (READ_ONCE(fx.live))
			mod_delayed_work(CT_SYSTEM_WQ, &jack_work, 0);
	}

	for (unsigned int i = 0; i < fx.n && !fx.mismatch; i++) {
		struct fx_ctl *c = &fx.c[i];
		struct snd_kcontrol_new kn = {
			.iface = c->raw || ct_fw_ctl_hidden(c->name) ? SNDRV_CTL_ELEM_IFACE_CARD :
				 SNDRV_CTL_ELEM_IFACE_MIXER,	/* RAW and the hidden ones: not in alsamixer */
			/* ALSA simple mixer strips the Capture Enum suffix and puts it in F4. */
			.name = !strcmp(c->name, FX_REC_SOURCE) ?
				"DSP Recording Source Capture Enum" : c->name,
			.info = fx_info,
			.get = fx_get,
			.put = fx_put,
			.private_value = i,
		};

		struct snd_kcontrol *k;

		if (c->registered || !wanted(c->name))
			continue;
		if (!strcmp(c->name, FX_MASTER) && c->slider && c->n_states == 101) {
			kn.access = SNDRV_CTL_ELEM_ACCESS_READWRITE | SNDRV_CTL_ELEM_ACCESS_TLV_READ;
			kn.tlv.p = fx_master_tlv;
		}
		if (!strcmp(c->name, FX_MASTER) && READ_ONCE(w2_test_fail_master)) {
			e = -EIO;				/* (test: as a refused snd_ctl_add) */
		} else {
			k = snd_ctl_new1(&kn, NULL);
			e = k ? snd_ctl_add(fx.atc->card, k) : -ENOMEM;	/* snd_ctl_add frees k on error */
		}
		if (e) {
			dev_warn(fx.atc->card->dev, "X-Fi 20K2 effects: control '%s' not created (%d)\n", c->name, e);
			if (!strcmp(c->name, FX_MASTER))
				master_err = e;
		} else {
			mutex_lock(&fx.lock);
			c->registered = true;
			c->kctl = k;
			mutex_unlock(&fx.lock);
			added++;
		}
	}
	dev_info(fx.atc->card->dev, "X-Fi 20K2 effects: %u firmware controls, %u ALSA controls added%s\n",
		 fx.n, added, fx.mismatch ? " (firmware mismatch: inactive)" : "");
	if (master_err) {
		/*
		 * No DSP Master = no desktop volume: the load fails (the loader halts the DSP, 'not started') instead of a DSP
		 * without it (Codex recheck 01ED0EB1). What registered stays registered (c->registered / kctl): the next load with
		 * this table registers only what is missing. No effect writes meanwhile.
		 */
		mutex_lock(&fx.lock);
		fx.live = false;
		mutex_unlock(&fx.lock);
		dev_err(fx.atc->card->dev, "X-Fi 20K2 effects: DSP Master could not be created (%d) - the DSP is not started\n",
			master_err);
		return master_err;
	}
	if (READ_ONCE(fx.live))			/* the original driver's mixer does nothing now: greyed in alsamixer, as the 20K1's */
		ct_legacy_controls(fx.atc->card, false);
	return 0;
}

/* ct_wm20k2.c, after the load's playback stream start (also when it failed): the routes that must come after it */
void ct_w2fx_stream_started(void)
{
	if (!fx.atc)
		return;
	mutex_lock(&fx.lock);
	fx_stream_ready = true;
	if (fx.live && !fx.gone) {
		spdif_tx_start();
		spdif_idle_start();			/* (before S/PDIF comes back after a sleep, below) */
	}
	if (fx.live && fx_mic_ok && (fx_mic_front || fx_route_test))	/* the load left the rear mic (Line-In: nothing, mic_apply) */
		mic_apply(fx_mic_front);
	if (fx_spdif_resume)			/* back from a sleep (an error: ct_w2fx_spdif_settle says so) */
		spdif_request(true);
	mutex_unlock(&fx.lock);
}

/* before any playback converter start: receiver 5 off (the rear routing), the wanted jack stays remembered */
void ct_w2fx_stream_stopping(void)
{
	if (!fx.atc)
		return;
	mutex_lock(&fx.lock);
	spdif_stop(fx.live);
	fx_stream_ready = false;
	if (fx_rx5_route && fx_mic_ok && !fx.gone) {
		if (fx_tap_test == 2) {		/* the front tap holds receiver 5 too */
			mic_tap(0);
			fx_tap_test = 0;
		}
		mic_route(0, false);
	}
	mutex_unlock(&fx.lock);
}

/* ct_w2rec.c (softirq): recording the mic (not What U Hear) - its right channel then goes to both sides. One scalar, set
 * under fx.lock wherever the source changes (Codex final, 2026-11-30: the timer searched the table by name, unlocked, while
 * a mode switch replaced it) */
bool ct_w2fx_rec_mono(void)
{
	return READ_ONCE(fx_rec_mic);
}

void ct_w2fx_init(struct ct_atc *atc)
{
	mutex_init(&fx.lock);
	fx.atc = atc;
	fx.gone = false;		/* a rebind after ct_w2fx_free (Codex B3) */
	fx.live = false;
}

void ct_w2fx_free(void)
{
	if (!fx.atc)
		return;
	mutex_lock(&fx.lock);
	spdif_stop(false);
	fx.live = false;
	fx.gone = true;
	WRITE_ONCE(fx_route_in, false);
	mutex_unlock(&fx.lock);
	cancel_delayed_work_sync(&bass_work);
	cancel_delayed_work_sync(&ovr_work);
	cancel_delayed_work_sync(&front_on_work);
	cancel_delayed_work_sync(&jack_work);
	cancel_delayed_work_sync(&xover_work);
	cancel_work_sync(&surround_work);
	cancel_work_sync(&capture_work);
	if (fx_spk_on == 0)			/* don't leave the plain driver with silent speakers */
		ct20k2_speakers(fx.atc->hw, true);
	fx_spk_on = -1;
	if (fx_fhp_on == 0)			/* nor with a silent front panel */
		ct20k2_front_hp(fx.atc->hw, true);
	fx_fhp_on = -1;
	WRITE_ONCE(fx_rear_ovr, false);
	WRITE_ONCE(fx_rear_ovr_on, false);
	WRITE_ONCE(fx_front_off, false);
	fx_hp_jack_kctl = NULL;			/* (the control goes with the card; the poll is stopped) */
	fx_jack_in_kctl = NULL;
	fx_jack_in = -1;
	fx_hp_jack = false;
	mutex_lock(&fx.lock);
	for (unsigned int i = 0; i < fx.n; i++)
		free_ctl(&fx.c[i]);	/* the ALSA controls stay until the card goes; their callbacks see 'gone' / no states */
	/* a rebind of the card with the module loaded starts from nothing (Codex B3): no table, no stale kctl pointers, every
	 * driver control registered again on the new card */
	memset(fx.c, 0, sizeof(fx.c));
	fx.n = 0;
	fx.mismatch = false;
	fx_boost_added = fx_jack_added = fx_mute_added = fx_rtest_added = fx_ttest_added = fx_cutoff_added = false;
	fx_inuse_added = false;
	WRITE_ONCE(fx_inuse_kctl, NULL);
	fx_front_plug = fx_rear_jack = fx_auto_seen = -1;
	fx_chain_added = false;
	fx_chain_kctl = NULL;
	memset(chain_want, 0, sizeof(chain_want));
	memset(chain_at, 0, sizeof(chain_at));
	fx_svm_added = fx_scout_added = fx_mm_added = false;
	svm_pg = 0;
	mm_fit = false;
	fx_mic_ok = fx_tap_ok = fx_front_on = fx_mic_gated = fx_stream_ready = fx_rx5_route = false;
	fx_spdif_at = fx_spdif_tx_at = fx_spdif_added = fx_spdif_resume = false;
	fx_spdif_kctl = NULL;
	fx_spdif = (struct ct_spdif_layout){ };
	fx_line_kctl = NULL;
	fx_rec_ok = fx_line_at = fx_line_added = false;	/* (want, level and fx_line_adc stay: the card's ADC, the user's choice) */
	fx_tap_test = 0;
	fx_route_test = 0;			/* a diagnostic route must not carry over to the next card (Codex recheck B3) */
	WRITE_ONCE(fx_capturing, false);	/* (Codex final) the capture state and the card belong to this binding */
	WRITE_ONCE(fx_rec_mic, true);
	mutex_unlock(&fx.lock);
	WRITE_ONCE(fx.atc, NULL);		/* a late capture notification returns early (ct_w2fx_capture checks it) */
}
