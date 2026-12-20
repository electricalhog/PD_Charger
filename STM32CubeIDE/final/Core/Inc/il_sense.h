/**
 * @file    il_sense.h
 * @brief   MCU-driven REF for the IL_MON amplifier (IL_REF_DRIVE,
 *          regulator_config.h): DAC3 CH2 -> OPAMP3 internal follower -> PB1
 *          -> the AD8410A's tied REF1/REF2 (2026-12-17).  IL_MON at 0 A is
 *          then IL_REF_MV.  With IL_REF_DRIVE 0 both calls do nothing.
 *
 * The MCP6C02 differential path (IL_SENSE_DIFF, 2026-12-08) that used to live
 * here was removed 2026-12-18 (last in 6ad12bd).
 */
#ifndef IL_SENSE_H
#define IL_SENSE_H

#include <stdint.h>
#include "regulator_config.h"

#ifdef __cplusplus
extern "C" {
#endif

/** DAC3 CH2 code for IL_REF_MV (3.3 V reference). */
#define IL_REF_DAC_COUNTS ((IL_REF_MV * DAC_FULL_SCALE_COUNTS + 1650u) / 3300u)

/** DAC3 CH2 to IL_REF_DAC_COUNTS, OPAMP3 as its follower onto PB1.  After
 *  MX_DAC3_Init, before adc_monitor_init and il_zero_measure (which needs
 *  REF settled). */
void il_sense_ref_init(void);

/** Move REF (mV, clamped to 3000).  COMP1's zero follows it:
 *  regulator_start re-measures that each start (il_zero_measure). */
void il_sense_set_ref_mv(uint32_t mv);

#ifdef __cplusplus
}
#endif

#endif /* IL_SENSE_H */
