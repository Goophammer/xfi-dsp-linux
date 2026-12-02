/* SPDX-License-Identifier: GPL-2.0 */
/* X-Fi Titanium (20K2) Windows-mode test, milestone 1 - see ct_wm20k2.c */
#ifndef CT_WM20K2_H
#define CT_WM20K2_H

struct ct_atc;
struct kobject;

#include <linux/types.h>

/* the running converter loop (ct_wm20k2_loop_access): loop NULL = no stream */
struct ct_wm20k2_loop {
	u32 *loop;		/* CPU address of device address sa */
	u32 sa, la, ch;		/* loop device addresses, S32 channels per frame */
	u32 ca;			/* the converter's current read address (raw register) */
};

int ct_wm20k2_init(struct ct_atc *atc, struct kobject *kobj);
bool ct_wm20k2_loaded_mode(const char *mode);	/* that firmware is loaded and no command runs */
bool ct_wm20k2_board_ok(void);	/* ct_wm20k2_init found a qualified board (0043 rev 03/04, T0/S5) */
/* reg_access (measurement): one SVM word of the running hp load, check + access under the loader lock; 0, -EPERM,
 * -ENODEV, -EBUSY */
int ct_wm20k2_svm_word(u32 reg, u32 *val, bool write);
int ct_wm20k2_loop_access(int (*fn)(void *ctx, const struct ct_wm20k2_loop *li), void *ctx);
int ct_wm20k2_rec_access(int (*fn)(void *ctx, const struct ct_wm20k2_loop *li), void *ctx);	/* recording loop */
u32 ct_wm20k2_play_channels(void);	/* the loaded firmware's playback width, 0 = none */
int ct_wm20k2_task(u32 pc, u32 cmd);	/* a DSP kernel command (add 3 / remove 5 / swap 0xa) */
void ct_wm20k2_free(struct kobject *kobj);
int ct_wm20k2_suspend(struct ct_atc *atc);	/* atc_suspend: stop, lift the freeze; -EBUSY: a command still runs, refuse */
void ct_wm20k2_resume(struct ct_atc *atc);	/* atc_resume: load the DSP again if it ran */

#endif /* CT_WM20K2_H */
