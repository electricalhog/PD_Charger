/**
 * unified_control.h — the unified modulation (unified_modulation.h) on the
 * HRTIM: one edge program for buck, buck-boost and boost
 * (plans/zvs-unified-modulation.md).
 *
 * Every output from its own compares, no dead-time generator; Timers A, B
 * and D at the switching period, starting together:
 *
 *   Timer A  CMP1 E1        TA2 (Q2) off       SW1 rises on the valley current
 *            CMP2 E1 + dt1  TA1 (Q1) on
 *            CMP3 E3        TA1 (Q1) off       SW1 falls on i_b
 *            CMP4 E3 + dt3  TA2 (Q2) on, through the period end to E1
 *   Timer B  CPT1, CPT2     EEV4 (COMP1: IL_MON rises through the anchor threshold in d1)
 *            CMP2 auto-delayed: CPT1 + D         TB2 (Q4) off = E2   SW2 rises on i_a
 *            CMP4 auto-delayed: CPT2 + D + dt2   TB1 (Q3) on
 *            CMP1 the timeout: no capture by here, CMP2 and CMP4 count from it
 *            CMP3 E4        TB1 (Q3) off       SW2 falls on the valley current
 *   Timer D  CMP3 E4 + dt4  TB2 (Q4) on (TIMEVNT5), through the period end to E2
 *
 * E1 = UC_BASE_NS after the period start, E3 and E4 at d1 + d2 and
 * d1 + d2 + d3 after it; E2 follows L1's current (um_anchor).  Dead times
 * are each node's ZVS transition time C V / |i| (clamped), or the shortest
 * where the current is on the wrong side.  With the anchor off or out of
 * reach the threshold sits at uc_peak_protect_ma: d1 then ends at its time,
 * or early if L1 gets there (a peak limit).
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
extern volatile uint16_t uc_peak_protect_ma;   /**< COMP1's threshold without the anchor (ends d1) */
extern volatile uint8_t  uc_anchor_enable;     /**< 1: E2 from IL_MON's crossing in d1             */
extern volatile uint16_t uc_sense_delay_ns;    /**< IL_MON + COMP1 + resync lag                    */
extern volatile uint16_t uc_anchor_window_ns;  /**< timeout after the planned crossing             */
extern volatile uint16_t uc_anchor_min_ma;     /**< lowest anchor threshold                        */
extern volatile uint16_t uc_anchor_above_valley_ma; /**< threshold at least this over the valley   */
extern volatile uint16_t uc_anchor_delay_min_ns;    /**< shortest crossing -> E2                   */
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
extern volatile uint32_t uc_anchor_hits, uc_anchor_misses, uc_anchor_off; /**< per PID cycle: Timer B CPT1 seen */
extern volatile int16_t  uc_anchor_err_ns;   /**< last capture - planned crossing                */
extern volatile uint16_t uc_thr_ma;          /**< COMP1 threshold written                       */
extern volatile float    uc_valley_est_a;    /**< model: where L1's valley is now [A]           */
extern volatile int16_t  uc_d1_extra_ns;     /**< d1 unbalanced by this to move the valley      */
extern volatile float    uc_valley_slew_a;   /**< tunable: most valley move per PID cycle [A]   */

/** One period's edges, ticks from the period start. */
typedef struct
{
    uint32_t a_cmp[4];   /**< Timer A CMP1-4                                   */
    uint32_t b_cmp[4];   /**< Timer B CMP1 (timeout), CMP2 (D), CMP3 (E4), CMP4 (D + dt2) */
    uint32_t d_cmp3;     /**< Timer D CMP3, E4 + dt4                           */
    uint32_t cross;      /**< planned sensed crossing (telemetry)              */
    float    thr_a;      /**< COMP1 threshold [A]                              */
    bool     anchored;
    /* the quiet intervals, for the ADC trigger: [start, end) ticks, d1..d4 */
    uint32_t iv_s[4], iv_e[4];
} UcEdges;

/** Plan one period: the law at (v_in, v_out, i_out), dead times, ticks.
 *  per_ticks / t_s: the running period; t_tick_s: until the next call (the
 *  valley's move is spread over it).  False: out of reach (edges unchanged). */
bool uc_plan(float v_in, float v_out, float i_out_a, uint32_t per_ticks, float t_s, float t_tick_s, UcEdges *e);

/** Outputs off, the current program saved, Timers A and B's sources set to
 *  the unified program and *e written (preloaded; the caller updates). */
void uc_enter(const UcEdges *e);

/** Compares of one period (preloaded; the caller holds the update). */
void uc_write(const UcEdges *e);

/** Once per PID cycle: was the last period anchored (Timer B CPT1)? */
void uc_anchor_poll(const UcEdges *last);

/** Outputs off, the saved program back (preloaded; the caller re-applies
 *  its mode and updates). */
void uc_leave(void);

#endif /* UNIFIED_CONTROL_H */
