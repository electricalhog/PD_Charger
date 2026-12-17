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
 * Valley anchor for d3 (unified_control.c): COMP1 sees IL_MON fall through
 * a threshold at a known time in d3, and the HRTIM ends d3 a fixed delay
 * after that crossing, so the period ends at the planned valley whatever
 * current it started from.
 */
typedef struct
{
    float t_blank;    /**< comparator blind until here [s from period start] */
    float t_anchor;   /**< planned crossing [s]                              */
    float i_thr;      /**< COMP1 threshold, the sensed current at t_anchor [A] */
    float t_delay;    /**< crossing -> d3 end [s]                            */
    bool  usable;     /**< false: d3 ends at its time (no anchor this tick)  */
} UmAnchor;

typedef struct
{
    float settle;      /**< IL_MON settles this long after SW2 rises [s]    */
    float edge_guard;  /**< and this long after SW1 falls [s]               */
    float sense_delay; /**< IL_MON + COMP1 lag behind L1's current [s]      */
    float margin;      /**< the anchor at least this long after t_blank [s] */
    float i_thr_min;   /**< lowest threshold IL_MON resolves [A]            */
    float delay_min;   /**< shortest crossing -> edge delay [s]             */
} UmAnchorCfg;

void um_anchor(const UmInput *in, const UmPlan *p, const UmAnchorCfg *c, UmAnchor *a);

/** Zero-voltage transition time of a node of capacitance c [F] swinging v [V]
 *  on current i [A] (c v / |i|); hard (i on the wrong side or too small for
 *  the swing) returns -1. */
float um_transition_s(float c, float v, float i);

#endif /* UNIFIED_MODULATION_H */
