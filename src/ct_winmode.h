/* SPDX-License-Identifier: GPL-2.0 */
/* Windows mode in the kernel: run the X-Fi DSP as Creative's Windows driver sets it up - see ct_winmode.c */
#ifndef CT_WINMODE_H
#define CT_WINMODE_H

#include <linux/types.h>

struct ct_atc;
struct kobject;
struct snd_card;

/* Firmware replay spacing shared by both 20K1 and 20K2. */
unsigned int ct_winmode_spacing_us(void);

int ct_winmode_init(struct ct_atc *atc, struct kobject *kobj);
void ct_winmode_free(struct kobject *kobj);
/* system sleep: halt + unfreeze before, reload Windows mode after (ctatc.c atc_suspend / atc_resume) */
void ct_winmode_suspend(void);
void ct_winmode_resume(void);
int ct_winmode_create_controls(struct ct_atc *atc);
/* playback converter of the loaded firmware (SRC index; 202 before any firmware) - ct_winplay.c */
u32 ct_winmode_src(void);
/* channels of the playback stream of the loaded firmware (2 or 8) */
u32 ct_winmode_channels(void);
/* recording converter of the loaded firmware (0 = none) - ct_winrec.c */
u32 ct_winmode_cap_src(void);
u32 ct_winmode_cap_channels(void);
/* recording the mic (not What U Hear): ct_winrec.c sends its full-level channel to both sides */
bool ct_winmode_rec_mono(void);
/* the firmware's master volume (Windows' volume slider, after the effects) - driven by ct_winplay's control */
#define WM_MASTER_NAME	"DSP Master Playback Volume"
int ct_winmode_set_master(unsigned int v);	/* -ENOENT: the firmware has none */
bool ct_winmode_has_master(void);
void ct_winmode_jack_create(struct ct_atc *atc);	/* 'Front Headphone Jack' (20K1 models with front sense), at card creation */
bool ct_winmode_running(void);
bool ct_winmode_rec_hold(void);	/* record silence: S/PDIF is chosen but not running */
/* a firmware with 7.1 input and a stereo route of its own (hp): ct_winplay tells which kind of sound plays; any context */
bool ct_winmode_route_input(void);
void ct_winmode_surround(bool on);
/* the card stopped answering (reads all ones, e.g. the card moved in its slot): stop touching it; any context */
void ct_winmode_card_gone(void);

/* both cards (ct_winmode.c, ct_w2fx.c): the original driver's mixer controls (all not named "DSP ...") inactive while a
 * DSP runs - alsamixer greys them - and active again when it stops */
void ct_legacy_controls(struct snd_card *card, bool active);
/* a firmware control registered as iface CARD, not in alsamixer (RAW ones are anyway) */
bool ct_fw_ctl_hidden(const char *name);
/* one op of a firmware control's state (w0 = op << 28 | address): a write inside the windows the shipped images' controls use
 * (per chip), a pause, or a DSP task entry - anything else makes the control table invalid */
bool ct_fw_ctl_op_ok(u32 w0, bool chip_20k2);

#endif /* CT_WINMODE_H */
