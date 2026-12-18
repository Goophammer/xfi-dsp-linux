/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Copyright (C) 2008, Creative Technology Ltd. All Rights Reserved.
 *
 * @File	cthw20k2.h
 *
 * @Brief
 * This file contains the definition of hardware access methord.
 *
 * @Author	Liu Chun
 * @Date 	May 13 2008
 */

#ifndef CTHW20K2_H
#define CTHW20K2_H

#include "cthardware.h"

int create_20k2_hw_obj(struct hw **rhw);
int destroy_20k2_hw_obj(struct hw *hw);
/* raw register access (BAR2) for ct_wm20k2.c */
u32 ct20k2_reg_read(struct hw *hw, u32 reg);
u32 ct20k2_diag_last_write(struct hw *hw, u32 reg);
void ct20k2_reg_write(struct hw *hw, u32 reg, u32 data);
void ct20k2_set_freeze(struct hw *hw, bool on);
void ct20k2_mic_boost(struct hw *hw, unsigned int db);
void ct20k2_adc_input(struct hw *hw, bool line, int db);
u32 ct20k2_gpio_data(struct hw *hw);			/* SB0880: bit 13 low = front headphones plugged */
void ct20k2_speakers(struct hw *hw, bool on);
void ct20k2_front_hp(struct hw *hw, bool on);		/* SB0880: GPIO 12, the front-panel headphones, also while frozen */		/* SB0880: GPIO 11, the speakers, also while frozen */

#endif /* CTHW20K2_H */
