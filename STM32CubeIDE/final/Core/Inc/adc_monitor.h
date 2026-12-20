/**
 * @file    adc_monitor.h
 * @brief   ADC measurement subsystem — scaling and DMA buffer management (NLSpec §14).
 *
 * Scaled measurements from four analog channels:
 *   - VD_MON (PA0 / ADC1_IN1)  — V_out [mV]   HRTIM-triggered, one sample per period
 *   - VS_MON (PA4 / ADC2_IN17) — V_in  [mV]   ADC2 free-running, 256x oversampled
 *   - ID_MON (PC1 / ADC2_IN7)  — I_out [mA]   ADC2 free-running, 256x oversampled
 *   - IS_MON (PB0 / ADC3_IN12) — I_in  [mA]   ADC3 free-running, 256x oversampled
 * IL_MON (PA1) is COMP1's input only; no ADC converts it.
 *
 * All scaling constants are in regulator_config.h (§3.3, §3.4, §14.2).
 *
 * NLSpec conformance: v0.1.2j §14
 */

#ifndef ADC_MONITOR_H
#define ADC_MONITOR_H

#include <stdbool.h>
#include <stdint.h>
#include "regulator_config.h"
#include "stm32g4xx.h"   /* ADC1 registers for adc_monitor_awd_window */

#ifdef __cplusplus
extern "C" {
#endif

/** Timer-synchronized scans (2026-10-22, plans/ccm-buck-50w.md section 9).
 *  HRTIM ADC trigger 1 (Timer C CMP4, once per switching period, placed by
 *  regulator.c in the quiet part of the period) starts both ADCs together:
 *    ADC1 regular [VD_MON (V_out), IS_MON (I_in)]
 *    ADC2 regular [VS_MON (V_in),  ID_MON (I_out)]
 *  one conversion per rank (no hardware oversampling), each scan into a
 *  circular DMA ring.  The ADC1 ring (64 periods) doubles as a per-period
 *  V_out trace (bu mem read adc1_dma_buffer).
 *  Why VD_MON was oversampled until now (2026-09-28): single samples read
 *  about 1.6 V sd that the scope did not see.  Those were 2.5-cycle samples
 *  from the 5.5 kohm divider at a random phase, right after other channels
 *  in a 4-channel scan: unsettled charge, not divider noise.  24.5 cycles
 *  at a fixed quiet phase is the test of that. */
/** Scan [V, V, I]: each divider is converted twice back to back and the
 *  first result is discarded, so the ADC's sample capacitor starts the kept
 *  sample at the divider's own voltage instead of the current channel's
 *  (2026-10-23, with the dividers' 1 nF caps removed).  The [V, I] variant
 *  (ADC_SYNC_DOUBLE_V 0) was removed 2026-12-18; see git history. */
#define ADC_SYNC_SCAN_LENGTH            3u
#define ADC_SYNC_RANK_V                 1u   /**< ring index of the kept V sample */
#define ADC_SYNC_RANK_I                 2u   /**< ring index of the current      */
#define ADC_SYNC_V_SAMPLING             LL_ADC_SAMPLINGTIME_24CYCLES_5   /**< VD_MON, VS_MON: 576 ns */
#define ADC_SYNC_I_SAMPLING             LL_ADC_SAMPLINGTIME_6CYCLES_5    /**< IS_MON, ID_MON (amplifier outputs) */
/** Scan timing at 42.5 MHz (PCLK/4): trigger to the start of rank 1's
 *  sampling; the kept V sample's window and its start after that; and the
 *  whole scan (37 cycles per V conversion, 19 for the current). */
#define ADC_SYNC_LATENCY_NS             50u
#define ADC_SYNC_V_SAMPLE_NS            576u
#define ADC_SYNC_V_START_NS             871u
#define ADC_SYNC_SCAN_NS                (871u * 2u + 447u)
/** Scans averaged for V_in, I_out and I_in (adc_monitor_update_slow). */
#define ADC_SYNC_AVG_SCANS              8u
/** Scans in i_out_lim_ma, the current limit's input.  ADC2's scan is
 *  256 x (37 + 37 + 19) clocks, 560 us, of which ID_MON is the last 114 us:
 *  the 8-scan mean spans 4.5 ms and lags about 2.3 ms, one scan about
 *  0.34 ms.  Into the pack the CCM limit's crossover is about kl / 0.17 ohm,
 *  2400 rad/s, and with the 8-scan mean it oscillated at a 10 ms period
 *  until SW_VIN_RISE (bench 2026-11-09 section 15). */
#define ADC_ID_LIMIT_SCANS              1u
/** adc_monitor_update runs adc_monitor_update_slow (the 8-scan means) every
 *  ADC_SLOW_DIVIDER-th call, 200 us at the 20 kHz PID rate; the limit's
 *  single scan and I_in every call. */
#define ADC_SLOW_DIVIDER                4u

#define ADC1_SCAN_LENGTH                ADC_SYNC_SCAN_LENGTH
#define ADC1_DMA_SCANS                  64u
#define ADC1_DMA_BUFFER_LENGTH          (ADC1_SCAN_LENGTH * ADC1_DMA_SCANS)
#define ADC2_DMA_SCANS                  32u
/** ADC2 [VS_MON, VS_MON, ID_MON] runs free with 256x oversampling, so each
 *  result is a switching-period mean (adc_monitor_init). */
#define ADC2_DMA_BUFFER_LENGTH          (ADC_SYNC_SCAN_LENGTH * ADC2_DMA_SCANS)
/** IS_MON (PB0) is also ADC3_IN12; ADC3 converts it free-running with
 *  256x oversampling, like ADC2's ID_MON, and i_in_ma is that period mean.
 *  ADC1's own IS_MON rank (one sample per period in the quiet phase) misses
 *  the input pulse in buck DCM: 31 mA for about 0.4 A at 15 V / 8.9 W
 *  (2026-11-04); it is converted but not read. */

/** DMA ring index of VD_MON within a scan */
#define ADC1_DMA_INDEX_VD_MON           ADC_SYNC_RANK_V  /**< the kept V_out sample */

/** The analog watchdog compares the 12-bit result directly (no
 *  oversampling).  With 8x oversampling until 2026-10-22 it saw data bits
 *  [15:4] of the unshifted sum (LL_ADC_ConfigAnalogWDThresholds note). */
#define ADC1_AWD_THRESHOLD_SHIFT        0u  /**< 12-bit value -> TR1 field */

/* =========================================================================
 * Measurement result structure
 * =========================================================================*/

/**
 * AdcMeasurements — latest scaled measurements from all five channels.
 *
 * Updated by adc_monitor_update / adc_monitor_update_slow from the
 * synchronized DMA rings (the PID ISR, and regulator_start).
 *
 * All values are in millivolts or milliamps (as labelled).  A value of 0
 * indicates the channel has not yet been sampled (e.g., at startup).
 */
typedef struct
{
    uint32_t v_out_mv;       /**< V_out measured via VD_MON divider [mV] */
    uint32_t v_in_mv;        /**< V_in measured via VS_MON divider [mV]  */
    uint32_t i_inductor_ma;  /**< 0: IL_MON is not converted since 2026-10-22 [mA]   */
    uint32_t i_out_ma;       /**< ID_MON, mean of ADC_SYNC_AVG_SCANS synchronized [mA] */
    uint32_t i_in_ma;        /**< IS_MON, the same [mA]                               */
    uint32_t i_out_lim_ma;   /**< ID_MON, mean of ADC_ID_LIMIT_SCANS (the limit)  [mA] */
} AdcMeasurements;

/* =========================================================================
 * Shared measurement state
 * =========================================================================*/

/**
 * adc_measurements — latest scaled measurement results.
 *
 * Written from the TIM7 PID ISR (adc_monitor_update) and, before the
 * regulator runs, from regulator_start (adc_monitor_scale_adc1_buffer).
 * Read from any context.
 *
 * All fields are uint32_t; 32-bit aligned writes on Cortex-M4 are atomic.
 * No mutex is required for single-writer/multiple-reader access (§9.1).
 */
extern volatile AdcMeasurements adc_measurements;

/** Raw DMA rings (12-bit counts, ADC_SYNC_SCAN_LENGTH per scan). */
extern volatile uint16_t adc2_dma_buffer[ADC2_DMA_BUFFER_LENGTH];
/** ADC1's ring. */
extern volatile uint16_t adc1_dma_buffer[ADC1_DMA_BUFFER_LENGTH];

/** Index of the newest complete scan in adc1_dma_buffer (from the DMA's
 *  remaining count). */
uint32_t adc_monitor_latest_scan(void);

/** For the PID ISR: updates adc_measurements (V_out newest sample, V_in and
 *  the currents) and returns the median of the last VOUT_MEDIAN_SAMPLES (9)
 *  VD_MON samples, in raw counts: the PID's V_out estimate.  One sample per
 *  switching period, so a single bad sample never reaches the result.    */
uint16_t adc_monitor_update(void);

/** ADC1 analog watchdog 1 on VD_MON (single channel), unfiltered.  The
 *  hardware filter (ADC_TR1.AWDFILT) never fired with VD_MON in a 4-channel
 *  scan (bench, 2026-09-28: flag set at once with AWDFILT 0, never with 1):
 *  it appears to count consecutive conversions of the sequence, not of the
 *  watched channel.  Confirm in the ISR with adc_monitor_vd_recent instead.
 *  Call before adc_monitor_start_adc1_dma (CFGR is written with ADSTART=0). */
void adc_monitor_awd_init(void);

/** The newest n (<= 8) VD_MON samples, newest first, including the scan in
 *  progress (VD_MON is its first conversion).                            */
void adc_monitor_vd_recent(uint16_t *out, uint32_t n);

/** Set the watchdog window [lt, ht] in raw counts; allowed while converting
 *  (checked on the bench, 2026-09-28). */
static inline void adc_monitor_awd_window(uint32_t lt, uint32_t ht)
{
    lt >>= ADC1_AWD_THRESHOLD_SHIFT;
    ht >>= ADC1_AWD_THRESHOLD_SHIFT;
    ADC1->TR1 = (lt & 0xFFFu) | (ADC1->TR1 & ADC_TR1_AWDFILT) | ((ht & 0xFFFu) << 16);
}

/** 12-bit VD_MON value of ring slot `scan`. */
static inline uint16_t adc_monitor_vd_at(uint32_t scan)
{
    return adc1_dma_buffer[scan * ADC1_SCAN_LENGTH + ADC1_DMA_INDEX_VD_MON];
}

/* =========================================================================
 * API
 * =========================================================================*/

/**
 * adc_monitor_init — Calibrate ADC1/ADC2, rewrite their sequences for the
 * synchronized scans, and bring up ADC3 (not in final.ioc).
 *
 * Must be called from regulator_init() after MX_ADC1_Init() and
 * MX_ADC2_Init(), and not from an ISR (it busy-waits on calibration).
 */
void adc_monitor_init(void);

/**
 * adc_monitor_start_adc1_dma — Start the ADC2 and ADC1 circular DMA rings
 * with their interrupts off: no CPU work per conversion.  Readers use
 * adc_monitor_update / adc_monitor_scale_adc1_buffer.
 *
 * Must be called from regulator_init() after adc_monitor_init().
 */
void adc_monitor_start_adc1_dma(void);

/**
 * adc_monitor_scale_adc1_buffer — adc_measurements from the rings outside
 * the PID ISR (regulator_start, before the first PID cycle): V_out from the
 * newest sample, V_in and the currents as in adc_monitor_update.
 */
void adc_monitor_scale_adc1_buffer(void);

#ifdef __cplusplus
}
#endif

#endif /* ADC_MONITOR_H */
