/**
 * unified_control.h — the unified modulation (unified_modulation.h) on the
 * HRTIM: one edge program for buck, buck-boost and boost
 * (plans/zvs-unified-modulation.md).
 *
 * Every output from its own two compares, no dead-time generator; Timers A
 * and B at the switching period, starting together:
 *
 *   Timer A  CMP1 E1        TA2 (Q2) off       SW1 rises on the valley current
 *            CMP2 E1 + dt1  TA1 (Q1) on
 *            CMP3 E3        TA1 (Q1) off       SW1 falls on i_b
 *            CMP4 E3 + dt3  TA2 (Q2) on, through the period end to E1
 *   Timer B  CMP1 E2        TB2 (Q4) off       SW2 rises on i_a
 *            CMP2 E2 + dt2  TB1 (Q3) on
 *            CMP3 E4        TB1 (Q3) off       SW2 falls on the valley current
 *            CMP4 E4 + dt4  TB2 (Q4) on, through the period end to E2
 *
 * E1 = UC_BASE_NS after the period start, then d1, d2, d3 apart; d4 wraps
 * through the period end.  Dead times are each node's ZVS transition time
 * C V / |i| (clamped), or the shortest where the current is on the wrong side.
 * Optional peak protection: TA1 also resets on EEV4 (COMP1, IL_MON over
 * uc_peak_protect_ma), blanked to E1.
 *
 * The caller (regulator.c, step 5u) runs the loop and holds the preload
 * (CR1 TxUDIS) around uc_write().
 */
#ifndef UNIFIED_CONTROL_H
#define UNIFIED_CONTROL_H

#include <stdbool.h>
#include <stdint.h>

#include "unified_modulation.h"

/* ---- Tunables (bench, live over SWD) ---- */
extern volatile uint8_t  uc_enable;            /**< 1: take over from DCM when eligible            */
extern volatile float    uc_i_zvs_a;           /**< ZVS current I [A]                               */
extern volatile uint16_t uc_d4_min_ns;         /**< shortest d4                                     */
extern volatile uint16_t uc_i_fwd_max_ma;      /**< loop's forward ceiling                          */
extern volatile uint16_t uc_i_rev_max_ma;      /**< loop's reverse floor (as a magnitude)           */
extern volatile float    uc_c_sw1_nf;          /**< SW1 node capacitance                            */
extern volatile float    uc_c_sw2_nf;          /**< SW2 node capacitance                            */
extern volatile uint16_t uc_dt_min_ns;         /**< dead time floor (and the hard-edge dead time)   */
extern volatile uint16_t uc_dt_max_ns;         /**< dead time ceiling                               */
extern volatile uint16_t uc_dt_fixed_ns;       /**< != 0: every dead time this, ZVS times ignored   */
extern volatile uint16_t uc_dt_permille;       /**< ZVS dead time = C V / |i| x this / 1000         */
extern volatile uint16_t uc_peak_protect_ma;   /**< COMP1 cuts Q1 over this; 0 = off                */
extern volatile int16_t  uc_i_open_ma;
extern volatile float    uc_loop_fc_hz;        /**< loop crossover [Hz]                             */
extern volatile float    uc_c_out_uf;          /**< output capacitance the gains assume [uF]        */         /**< != 0 (bench): open loop at this i_out          */

/* ---- Telemetry ---- */
extern volatile uint8_t  uc_active;
extern volatile uint8_t  uc_branch;
extern volatile int16_t  uc_valley_ma, uc_ia_ma, uc_ib_ma;
extern volatile uint16_t uc_d_ns[4];
extern volatile uint16_t uc_dt_ns[4];
extern volatile uint32_t uc_ticks, uc_plan_fails, uc_entries, uc_exits;

/** One period's edges, ticks from the period start. */
typedef struct
{
    uint32_t a_cmp[4];   /**< Timer A CMP1-4 */
    uint32_t b_cmp[4];   /**< Timer B CMP1-4 */
    /* the quiet intervals, for the ADC trigger: [start, end) ticks, d1..d4 */
    uint32_t iv_s[4], iv_e[4];
} UcEdges;

/** Plan one period: the law at (v_in, v_out, i_out), dead times, ticks.
 *  per_ticks / t_s: the running period.  False: out of reach (edges unchanged). */
bool uc_plan(float v_in, float v_out, float i_out_a, uint32_t per_ticks, float t_s, UcEdges *e);

/** Outputs off, the current program saved, Timers A and B's sources set to
 *  the unified program and *e written (preloaded; the caller updates). */
void uc_enter(const UcEdges *e);

/** Compares of one period (preloaded; the caller holds the update). */
void uc_write(const UcEdges *e);

/** Outputs off, the saved program back (preloaded; the caller re-applies
 *  its mode and updates). */
void uc_leave(void);

#endif /* UNIFIED_CONTROL_H */
