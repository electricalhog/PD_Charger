/**
 * unified_modulation.h — one edge law for every V_in / V_out ratio
 * (plans/zvs-unified-modulation.md).
 *
 * Both legs switch once per period, in a fixed order, with L1's current i
 * (SW1 -> SW2 positive) starting and ending at a valley:
 *
 *   d1  Q1 + Q4   v_L = +V_in           i: valley -> i_a
 *   d2  Q1 + Q3   v_L = V_in - V_out    i: i_a    -> i_b
 *   d3  Q2 + Q3   v_L = -V_out          i: i_b    -> valley
 *   d4  Q2 + Q4   v_L = 0               i: held at the valley
 *
 * Edges: SW1 rises at 0, SW2 at d1, SW1 falls at d1 + d2, SW2 at
 * d1 + d2 + d3.  With the valley below zero and i_a, i_b above it, L1's
 * current swings every node the way its next FET turns on: all four edges
 * are zero-voltage.  The law is the same below, at and above V_in, so there
 * is no buck / boost / buck-boost mode and no static leg: both high sides
 * refresh their bootstrap every period (Q2 in d3 + d4, Q4 in d4 + d1).
 *
 * The output takes charge while Q3 is on (d2 + d3).  um_plan() picks the
 * shape that puts the commanded charge i_out * T there, continuous in i_out:
 *   REVERSE  i_out below the light-load triangle (d2 = 0): that triangle
 *            lowered by w < 0 (the output gives charge back);
 *   FORWARD  d2 grows from 0 with i_a (buck side) or i_b (boost side) held at
 *            the ZVS current, d4 taking the rest of the period;
 *   PEAK     d4 at its shortest: the plateau rises by e above the ZVS current
 *            with the valley held, d2 shortening to keep the period (still
 *            ZVS on every edge; the charge peaks at an e that depends on
 *            V_in and V_out only);
 *   HEAVY    past that peak: the PEAK shape lifted by w > 0 (the valley
 *            rises; two edges lose ZVS once it crosses zero, as in
 *            four-switch CCM).
 *
 * Pure arithmetic: no HAL, host-tested in tests/unified_modulation.
 */
#ifndef UNIFIED_MODULATION_H
#define UNIFIED_MODULATION_H

#include <stdbool.h>
#include <stdint.h>

typedef struct
{
    float v_in;     /**< input voltage [V]                                  */
    float v_out;    /**< output voltage [V]                                 */
    float i_out;    /**< average current into the output this period [A], signed */
    float l;        /**< L1 [H]                                             */
    float t;        /**< switching period [s]                               */
    float i_zvs;    /**< ZVS current [A]: valley -i_zvs and the plateau at +i_zvs at light load */
    float d4_min;   /**< shortest freewheel [s] (bootstraps, ADC window)    */
} UmInput;

enum { UM_BRANCH_REVERSE = 0u, UM_BRANCH_FORWARD = 1u, UM_BRANCH_PEAK = 2u, UM_BRANCH_HEAVY = 3u };

typedef struct
{
    float d1, d2, d3, d4;   /**< interval lengths [s], sum = t                 */
    float i_valley;         /**< current at 0 and at d1 + d2 + d3 [A]          */
    float i_a;              /**< at d1, SW2 rises [A]                          */
    float i_b;              /**< at d1 + d2, SW1 falls [A]                     */
    float q;                /**< charge into the output over the period [C]    */
    uint8_t branch;         /**< UM_BRANCH_*                                   */
} UmPlan;

/** The edge law.  False (out untouched) when v_in, v_out, l, t or i_zvs are
 *  not positive or d4_min leaves no room for the light-load triangle. */
bool um_plan(const UmInput *in, UmPlan *out);

/** L1's current at time s into the period, as planned. */
float um_current_at(const UmInput *in, const UmPlan *p, float s);

/** Charge into the output over a planned period, integrated from the shape
 *  (the check on p->q). */
float um_charge_out(const UmPlan *p);

/**
 * Anchor for d1 (unified_control.c): COMP1 sees IL_MON rise through a
 * threshold in d1 (SW2 low since the last period's d3, so IL_MON has
 * settled), Timer B captures the crossing and ends d1 (E2) a fixed delay
 * later.  L1's current at E2 is then i_a whatever current the period started
 * from: the anchor pins the waveform each period, which timed edges cannot
 * (their volt-seconds balance, so L1's DC current has no restoring force).
 * With no crossing by t_timeout, E2 = t_timeout + t_delay (later than
 * planned, so L1 ends d1 higher: the direction that brings the crossing
 * back).  Times from E1 (SW1 rising).
 */
typedef struct
{
    float i_thr;      /**< COMP1 threshold [A]                                    */
    float t_delay;    /**< sensed crossing -> E2 [s]                              */
    float t_timeout;  /**< no capture by here: E2 = t_timeout + t_delay [s from E1] */
    bool  usable;     /**< false: no threshold fits; t_timeout puts E2 where planned */
} UmAnchor;

typedef struct
{
    float sense_delay; /**< IL_MON + COMP1 + resync lag behind L1's current [s] */
    float window;      /**< t_timeout this long after the planned crossing [s] */
    float i_thr_min;   /**< lowest threshold IL_MON resolves [A]              */
    float above_valley;/**< the threshold at least this over the valley [A]   */
    float delay_min;   /**< shortest crossing -> E2 delay [s]                 */
} UmAnchorCfg;

void um_anchor(const UmInput *in, const UmPlan *p, const UmAnchorCfg *c, UmAnchor *a);

/** Zero-voltage transition time of a node of capacitance c [F] swinging v [V]
 *  on current i [A] (c v / |i|); hard (i on the wrong side or too small for
 *  the swing) returns -1. */
float um_transition_s(float c, float v, float i);

#endif /* UNIFIED_MODULATION_H */
