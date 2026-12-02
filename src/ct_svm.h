/* SPDX-License-Identifier: GPL-2.0 */
/*
 * ct_svm.h - SVM Strength (2026-11-30), both cards: ct_winmode.c (XtremeGamer) and ct_w2fx.c (Titanium).
 * SVM is Creative's AGC compressor (STATUS 'SVM PARAMETERS', analysis/svm): its 'on' state writes gainOrUnity, mutes the
 * make-up gain (postGain, 8.24) while its filters change, and ends with postGain = +22 dB; the slope word (1/ratio, FRACT 1.31,
 * postGain + 0x14) is 0.4 from the load. "DSP SVM Strength Playback Volume" (0..100 %, 100 = Creative's words exactly) scales
 * both from the measurement (analysis/svm/strength_tables.py): quiet sounds get S % of the +22 dB, the loud end (-6 dBFS)
 * S % of Creative's -4.4 dB - 0 % = no effect. The words go on to 150 % (+33 dB quiet, the loud end staying at 100 %'s), but
 * only Scout Mode uses that since 2026-12-01 (user: 'remove the SVM slider from reaching 150 %, only let Scout Mode set it';
 * the slider went to 150 before - a saved value above 100 is taken as 100).
 * Written only while SVM is on; 'off' writes postGain 1.0 and gainOrUnity 0, the strength has no effect then.
 * "DSP SVM Scout Mode Playback Switch" (2026-11-30, user: 'a toggle for Scout Mode, SVM at 150 % + cranked up speed'): while
 * on, strength 150 and the release word (postGain + 0x0c; both loads, hp and ent51, write 0x283e and nothing else does)
 * as fast as SVM's attack (the attack word 0x0340a3f5, both loads, = 5296x Creative's release): after a loud sound the
 * quiet ones come back at once instead of after 2-5 s (analysis/svm scout_check: x16 0.40 s, x64 0.15 s; user 2026-11-30 in
 * Counter-Strike, live with scout_speed.sh: 'the fastest, sounds smoother' - it was 16x before). Off: the strength slider and
 * Creative's release again. Like the strength it waits while SVM is off; SVM off also puts Creative's release back.
 */
#ifndef CT_SVM_H
#define CT_SVM_H

#include <linux/types.h>

#define CT_SVM_SWITCH		"DSP SVM Playback Switch"
#define CT_SVM_STRENGTH		"DSP SVM Strength Playback Volume"
#define CT_SVM_STRENGTH_MAX	100	/* the slider's top: Creative's SVM */
#define CT_SVM_STRENGTH_DEF	100
#define CT_SVM_SCOUT_STRENGTH	150	/* Scout Mode's (the words' table goes this far) */
#define CT_SVM_SLOPE_OFF	0x14	/* the slope word: postGain + 0x14 */
#define CT_SVM_SCOUT		"DSP SVM Scout Mode Playback Switch"
#define CT_SVM_RELEASE_OFF	0x0c	/* the release word: postGain + 0x0c */

/* the switch's 'on' state (n op pairs): postGain's address if it is Creative's SVM as measured, else 0 */
u32 ct_svm_fit(const u32 *on_ops, u32 n);
/* the postGain and slope words for strength s (clamped to 0..CT_SVM_SCOUT_STRENGTH) */
void ct_svm_words(unsigned int s, u32 *postgain, u32 *slope);
/* all three words SVM on writes: strength s, or Scout Mode (strength 150, the fast release); scout false = Creative's release */
void ct_svm_state(unsigned int s, bool scout, u32 *postgain, u32 *slope, u32 *release);

#endif
