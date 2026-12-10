/**
 * @file    il_sense.h
 * @brief   Bidirectional inductor-current sense for the MCP6C02T-020 test part
 *          (IL_SENSE_DIFF, regulator_config.h).
 *
 * Signal path (2026-12-08):
 *   DAC3 CH2 (internal, IL_REF_DAC_COUNTS)
 *     -> OPAMP3 VINP (VP_SEL = 11, RM0440 25.5.3)
 *     -> OPAMP3, output on PB1 (OPAINTOEN = 0), inverting input on PB2
 *        (VM_SEL = 00): a follower closed externally
 *     -> PB1 -> R_iso -> REF node (MCP6C02T REF pin, bypass cap to GND)
 *        -> PB2, with a small cap PB1 -> PB2.
 *   Bench values to choose (not set by firmware): R_iso 10-47 ohm, REF
 *   bypass 100 nF-1 uF, PB1-PB2 cap ~100 pF-1 nF.  Without the external
 *   wiring PB2 floats and OPAMP3 runs open loop: wire PB2 before flashing.
 *   Amp output = REF + 20 x I x 5 mohm, wired to PA1 (COMP1_INP, peak current
 *   mode, unchanged) and to PB12 (ADC1_IN11).
 *   ADC1 channel 11, differential: PB12 - PB1 (PB1 is ADC1_INN11).  The REF
 *   level and its error drop out of the reading; 0 A is code 2048.
 *
 * The conversion takes ADC1's current rank, which converted IS_MON while
 * i_in_ma comes from ADC3 (IS_MON_ADC3_MEAN), so the HRTIM-triggered scan
 * keeps its length and timing: [VD_MON, VD_MON, IL] once per switching period
 * at the quiet phase.  It is the inductor current at that phase, not the
 * period mean.
 *
 * Result: adc_measurements.i_l_diff_ma (signed).  i_inductor_ma stays 0, so
 * the regulator's IL paths (regulator_il_ma, the CCM unclip) are unchanged
 * until the reading is checked on the bench.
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

/** Differential full scale: 4096 counts span 2 x VREF+ (RM0440 21.4.7).
 *  mA per 4096 counts = 2 x VREF_MV x 1000 / (R5 [mohm] x gain): 66000 for
 *  5 mohm x 20 V/V, i.e. 16.1 mA per count, +-33 A ADC range (the amp
 *  saturates first, near +-16 A at 1.65 V REF). */
#define IL_DIFF_MA_PER_4096 \
    ((2u * VREF_MV * 1000u) / (INDUCTOR_SHUNT_R5_MOHM * IL_MON_GAIN_VV))

/** Code for VINP = VINN. */
#define IL_DIFF_ZERO_COUNTS 2048
/** IL_ZERO_TRIM_MV in differential counts (2 x VREF_MV per 4096), rounded. */
#define IL_DIFF_TRIM_COUNTS \
    (((IL_ZERO_TRIM_MV) * 4096 + ((IL_ZERO_TRIM_MV) < 0 ? -(int32_t)VREF_MV : (int32_t)VREF_MV)) / (2 * (int32_t)VREF_MV))

/** The code read at 0 A: IL_DIFF_ZERO_COUNTS + IL_DIFF_TRIM_COUNTS at boot
 *  (2038).  Runtime so the bench can re-trim it (bu mem write). */
extern volatile int16_t il_sense_zero_counts;

/** DAC3 CH2 to IL_REF_DAC_COUNTS, OPAMP3 as its follower onto PB1, PB1 and
 *  PB12 analog.  After MX_DAC3_Init, before adc_monitor_init and
 *  il_zero_measure (which needs REF settled). */
void il_sense_ref_init(void);

/** Move REF (mV, clamped to IL_REF_MAX_MV).  COMP1's zero follows it:
 *  regulator_start re-measures that each start (il_zero_measure). */
void il_sense_set_ref_mv(uint32_t mv);

/** Signed inductor current [mA] from one differential ADC1 result. */
static inline int32_t il_sense_diff_to_ma(uint32_t raw)
{
    return (((int32_t)raw - (int32_t)il_sense_zero_counts) * (int32_t)IL_DIFF_MA_PER_4096) / 4096;
}

#ifdef __cplusplus
}
#endif

#endif /* IL_SENSE_H */
