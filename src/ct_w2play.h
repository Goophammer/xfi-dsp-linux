/* SPDX-License-Identifier: GPL-2.0 */
/* X-Fi Titanium (20K2) ALSA playback into the DSP's converter loop (test stage) - see ct_w2play.c */
#ifndef CT_W2PLAY_H
#define CT_W2PLAY_H

struct ct_atc;
int ct_w2play_create(struct ct_atc *atc);	/* PCM device 6 on a 20K2; nothing on other chips */

#endif /* CT_W2PLAY_H */
