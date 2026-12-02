/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Creative X-Fi 20K1: the Windows mode's transport buffers, control setup and debug sysfs (ct_dsp_fx.c)
 */
#ifndef CT_DSP_FX_H
#define CT_DSP_FX_H

#include <linux/types.h>

struct ct_atc;

/* Windows mode: the 'audio' transport buffer that converter SRC 202 loops (device address *devaddr) - ct_winplay.c */
void *ct_dsp_fx_audio_buf(u32 *devaddr, size_t *size);
/* Windows mode's recording loop (device addresses WIN_REC_VA..): CPU address, or NULL (needs xfer_full_mem) */
void *ct_dsp_fx_rec_buf(u32 *devaddr, size_t *size);
/* transport buffer by firmware buffer id (0 default, 1 buf72, 2 buf32, 3 audio, 4..19 pt0..15, 20 BAR3, 21 BAR3+1MB;
 * src/fw_blob.py): bus address, CPU address (NULL for BAR3). Returns 0, or -ENOENT if not allocated. */
int ct_dsp_fx_xfer_buf(unsigned int id, u64 *bus, void **cpu);
/* bus address behind device address dev, from our page tables (firmware DEVLO/DEVHI ops) */
int ct_dsp_fx_devpage(u32 dev, u64 *bus);
/* converter loop: device start address and length in bytes (win_loop_frames) */
void ct_dsp_fx_loop(u32 *sa, u32 *bytes);

int  ct_dsp_fx_init(struct ct_atc *atc);
void ct_dsp_fx_free(struct ct_atc *atc);
int  ct_dsp_fx_create_controls(struct ct_atc *atc);
int  ct_dsp_fx_sysfs_init(struct ct_atc *atc);
void ct_dsp_fx_sysfs_free(struct ct_atc *atc);

#endif /* CT_DSP_FX_H */
