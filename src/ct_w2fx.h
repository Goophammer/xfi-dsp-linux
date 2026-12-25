/* SPDX-License-Identifier: GPL-2.0 */
/* X-Fi Titanium (20K2): the DSP firmware's effect controls - see ct_w2fx.c */
#ifndef CT_W2FX_H
#define CT_W2FX_H

#include <linux/types.h>

struct ct_atc;

void ct_w2fx_init(struct ct_atc *atc);
int ct_w2fx_validate(const u8 *d, size_t size, size_t off, u32 count);	/* before a load: 0 = the controls parse */
int ct_w2fx_loaded(const u8 *d, size_t size, size_t off, u32 count);	/* after a successful DSP load; error: no effects */
void ct_w2fx_stream_started(void);	/* a playback converter verified running: the front-mic route may go on */
void ct_w2fx_stream_stopping(void);	/* before a converter start: receiver 5 off */
void ct_w2fx_offline(bool dead);	/* before a load / halt: no register writes from the controls */
void ct_w2fx_suspend(void);	/* before a sleep: as offline, S/PDIF stays chosen */
void ct_w2fx_spdif_settle(void);	/* the load after a sleep ended: S/PDIF is back, or the controls say it isn't */
bool ct_w2fx_rec_hold(void);	/* record silence: S/PDIF not back yet after a sleep (ct_w2rec.c) */
void ct_w2fx_free(void);
void ct_w2fx_jack_create(struct ct_atc *atc);	/* 'Front Headphone Jack', at card creation (ct_w2play_create) */
bool ct_w2fx_rec_mono(void);	/* the recording source is the mic (ct_w2rec.c) */
bool ct_w2fx_route_input(void);	/* the firmware routes stereo vs multichannel input (ct_w2play.c, lock-free) */
void ct_w2fx_surround(bool on);	/* multichannel sound seen (atomic context ok) */
void ct_w2fx_capture(bool on);	/* the DSP capture started/stopped (atomic context ok) */

#endif /* CT_W2FX_H */
