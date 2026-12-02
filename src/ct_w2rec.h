/* SPDX-License-Identifier: GPL-2.0 */
/* X-Fi Titanium (20K2): ALSA capture from the DSP's recording writer, PCM device 7 - see ct_w2rec.c */
#ifndef CT_W2REC_H
#define CT_W2REC_H

struct ct_atc;

int ct_w2rec_create(struct ct_atc *atc);

#endif /* CT_W2REC_H */
