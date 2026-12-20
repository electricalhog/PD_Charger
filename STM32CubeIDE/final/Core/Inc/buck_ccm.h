/**
 * @file    buck_ccm.h
 * @brief   Buck forced-CCM modulator: duty law and HRTIM edge timing
 *          (plans/ccm-buck-50w.md).  No HAL: host-tested by
 *          tests/buck_ccm/test_buck_ccm.c.
 *
 * Legs in buck CCM (regulator.c programs the registers from BuckCcmTiming):
 *   Q1 (TA1)  on at pulse_start (Timer A CMP4), off at Timer A CMP2
 *   Q2 (TA2)  on one dead time after Q1 (Timer C CMP2 -> Timer A event 3),
 *             through the period boundary, off at Timer A CMP3, one dead
 *             time before Q1 turns on again
 *   Q3 (TB1)  held on: off one dead time before Timer B rolls over (CMP2),
 *             on again one dead time after the refresh (CMP4)
 *   Q4 (TB2)  Q3's bootstrap refresh: on at the Timer B roll-over, off at
 *             CMP3.  Timer B's period is refresh_interval_ns, a multiple of
 *             the switching period, so the refresh lands at the start of
 *             every Nth period, inside Q2's on-time: both low sides on and
 *             L1 sees 0 V for refresh_ns.
 *
 * Duty law (voltage mode with input feedforward), once per PID cycle:
 *   t_on = T (V_ref (1 - r) + kp e + u) / V_in,   u += ki e dt
 * with r = refresh_ns / refresh_interval_ns, the share of the period in
 * which L1 sees 0 V instead of -V_out (volt-second balance:
 * D V_in = V_out (1 - r) + losses; u carries the losses).
 *
 * Current limit (2026-10-21), when gains->ilim_a > 0: the duty is built on
 * min(V_ref, v_lim), where
 *   v_lim += kl (I_lim - I) dt   (entered at the measured V_out once I > I_lim)
 * and the voltage integrator u holds while v_lim is the lower (anti-windup:
 * V_out sits below V_ref by design).  At the PID rate the converter is a
 * voltage source, so the loop gain is kl / (the load's incremental
 * resistance): kl is set for the stiffest load, a battery behind the output
 * switch (about 45 mOhm), which makes a fold into a resistor slow (time
 * constant R / kl, 50 ms into 25 ohm) but never oscillatory.  A current
 * controller referenced to the measured V_out was tried first (host test,
 * 2026-10-21): the delay of the V_out mean turns it into the same voltage
 * source, and its second integrator rang with a 25 ohm load (zeta 0.07).
 */
#ifndef BUCK_CCM_H
#define BUCK_CCM_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** buck_ccm_limit with slew_a_s > 0: 1, a falling limit slews down at the same rate; 0, it falls at once. */
#ifndef BUCK_CCM_SLEW_DOWN
#define BUCK_CCM_SLEW_DOWN 0
#endif

/** HRTIM ticks per microsecond: 170 MHz x 32 (regulator_config.h checks it). */
#define BUCK_CCM_TICKS_PER_US 5440u
/** Shortest non-zero compare and period value the HRTIM accepts at x32 (RM0440). */
#define BUCK_CCM_MIN_COMPARE  0x60u
/** Longest period / compare value (RM0440: 0xFFDF). */
#define BUCK_CCM_MAX_COMPARE  0xFFDFu

typedef struct
{
    uint32_t period_ns;            /**< switching period, Timers A, C, D */
    uint32_t pulse_start_ns;       /**< Q1 turn-on (Timer A CMP4)                 */
    uint32_t dt_ns;                /**< dead time on both legs, both edges        */
    uint32_t refresh_ns;           /**< Q4 refresh pulse                          */
    uint32_t refresh_interval_ns;  /**< Timer B period (multiple of period_ns)    */
    uint32_t min_on_ns;            /**< shortest Q1 pulse                         */
    uint32_t min_q2_end_ns;        /**< Q2 must be on this long before the period ends */
} BuckCcmTimingCfg;

typedef struct
{
    uint32_t a_cmp4;   /**< Q1 on (pulse start)       */
    uint32_t a_cmp2;   /**< Q1 off                    */
    uint32_t a_cmp3;   /**< Q2 off                    */
    uint32_t c_cmp2;   /**< Q2 on                     */
    uint32_t b_per;    /**< Timer B period: Q4 on     */
    uint32_t b_cmp2;   /**< Q3 off                    */
    uint32_t b_cmp3;   /**< Q4 off                    */
    uint32_t b_cmp4;   /**< Q3 on                     */
    uint32_t t_on_ns;  /**< Q1 on-time programmed     */
} BuckCcmTiming;

typedef struct
{
    float ki;        /**< integral gain [1/s]                         */
    float kp;        /**< proportional gain [V/V]                     */
    float kd;        /**< derivative gain on V_out [s] (damping)      */
    float u_min_v;   /**< integrator floor [V]                        */
    float u_max_v;   /**< integrator ceiling [V]                      */
    float dt_s;      /**< buck_ccm_update period [s]                  */
    float ilim_a;    /**< current limit [A]; <= 0: off                */
    float kl;        /**< limit integral gain [V/(A s)]               */
    float dt_lim_s;  /**< buck_ccm_limit period [s]                   */
    float kff_l;     /**< load-current feedforward: kff_l dI_out/dt [H] (L1: 4.7e-6) */
    float kff_r;     /**< and kff_r I_out [ohm] (the series drop)     */
    float slew_a_s;  /**< entry slew of the limit [A/s] (buck_ccm_limit_slew_from); <= 0: none */
} BuckCcmGains;

typedef struct
{
    float u_v;       /**< integrator: the loss voltage the feedforward misses [V] */
    int8_t clamp;    /**< last update: +1 at the longest pulse, -1 at the shortest */
    uint8_t limiting;/**< last update: the current limit set the duty           */
    uint8_t ramp;    /**< entry ramp (buck_ccm_limit_from) until I first reaches the limit: u runs */
    uint8_t slewing; /**< the slewed limit is under g->ilim_a (climbing)                   */
    uint8_t slew_on; /**< ilim_slew_a holds a history (slew_a_s > 0 and a limit set)        */
    uint8_t slew_entry; /**< u runs in this climb: from an entry (buck_ccm_limit_slew_from), or a step
                             mid-run once buck_ccm_limit has re-seated the reference (du_v) */
    float du_v;      /**< buck_ccm_limit: add to the law's u and clear (a mid-run re-seat, bumpless) [V] */
    float ilim_slew_a; /**< the limit acted on while slew_a_s > 0 [A]                       */
    uint8_t blind;   /**< open-loop entry window (buck_ccm_blind_begin): the law runs on v_blind_v, u
                          held; 1 begun, 2 the law has run in it (ref_blind_v valid) */
    float v_blind_v; /**< V_out latched at the entry, what the law sees while blind [V]          */
    float ref_blind_v; /**< the law's reference term in the window (for the bumpless end) [V]    */
    float v_lim_v;   /**< the limit's voltage reference [V] (valid while limiting) */
    float v_cmd_v;   /**< reference the duty is built on: min(V_ref, v_lim) [V]    */
    float v_prev_v;  /**< last V_out buck_ccm_update saw (derivative) [V]          */
    float i_out_a;   /**< output current for the feedforward, set by the caller [A] */
    float i_prev_a;  /**< its value at the last update [A]                          */
    uint32_t t_on_ticks; /**< last update's on-time in HRTIM ticks (184 ps): 1 ns
                              of duty is 9.6 mV at 24 V, 0.2 A into a battery */
    float v_floor_v; /**< no-reverse floor, set by the caller [V]; <= 0: off.  The
                          law's reference never goes below it while the current
                          limit is not acting, so with the integrator's offset
                          L1's average current settles at 0 A or above (a
                          battery on VBUS would otherwise drive power back into
                          V_in); while it acts, its positive target does.  It
                          must be the source's open-circuit voltage, not the
                          loaded V_out, or it holds L1 at its present current */
} BuckCcmState;

static inline uint32_t buck_ccm_ticks(uint32_t ns)
{
    return (ns * BUCK_CCM_TICKS_PER_US) / 1000u;   /* exact below 789 us */
}

/** Longest Q1 pulse the timing allows: Q2 must turn on at least
 *  min_q2_end_ns before the period ends. */
uint32_t buck_ccm_max_on_ns(const BuckCcmTimingCfg *c);

/** True when every edge of the configuration keeps its dead time, the
 *  refresh fits inside Q2's on-time, and every register value is in range. */
bool buck_ccm_cfg_valid(const BuckCcmTimingCfg *c);

/** Register values for a Q1 on-time (clamped to [min_on, max_on]). */
void buck_ccm_timing(const BuckCcmTimingCfg *c, uint32_t t_on_ns, BuckCcmTiming *out);
/** The same for an on-time in HRTIM ticks (BuckCcmState.t_on_ticks). */
void buck_ccm_timing_ticks(const BuckCcmTimingCfg *c, uint32_t t_on_ticks, BuckCcmTiming *out);

/** Refresh share r: the fraction of time L1 sees 0 V during the refresh. */
float buck_ccm_refresh_share(const BuckCcmTimingCfg *c);

/* CCM handover (plans/ccm-handover.md, 2026-11-06).  The period starts in
 * Q2's freewheel with Q4's refresh, so in steady buck CCM L1 is at its
 * valley at the period boundary; DCM leaves it at 0 A there.  One period
 * whose on-time differs by dt moves the boundary current by V_in dt / L
 * (the rest of the period's volt-seconds are unchanged), so the entry's
 * first period takes dt = I_v L / V_in (0 -> I_v) and the exit's last one
 * dt = -I_v L / V_in (I_v -> 0). */

/** L1's current at the period boundary for a mean of i_load_a, from the
 *  programmed edges: flat while Q4 refreshes (to b_cmp3, averaged over the
 *  refresh interval), down at -(v_out + v_fw) until Q1 turns on (a_cmp4),
 *  up during the on-time, down again to the period end.  v_fw is the
 *  freewheel path's drop (Q2 and Q3).  The rise is taken as the sum of the
 *  two falls (steady state), so only the fall voltage and the edge times
 *  enter, not the losses that lengthen the on-time.  Negative at light
 *  load [A]. */
float buck_ccm_boundary_a(const BuckCcmTimingCfg *c, const BuckCcmTiming *t, float i_load_a, float v_out_v,
                          float v_fw_v, float l_h);
/** The one-period on-time change [HRTIM ticks, signed] that moves L1's
 *  boundary current by di_a: di L / v_in. */
int32_t buck_ccm_handover_ticks(float di_a, float v_in_v, float l_h);

/** Integrator value for a bumpless entry from DCM at load current i_load_a:
 *  the series-resistance drop plus the dead-time drop (body diodes at vsd_v). */
float buck_ccm_u_initial(const BuckCcmTimingCfg *c, float i_load_a, float r_series_ohm, float vsd_v);

/** The current limit (buck_ccm.h top), once per dt_lim_s: sets s->v_cmd_v
 *  to min(V_ref, v_lim) and s->limiting.  With ilim_a <= 0, v_cmd = V_ref. */
void buck_ccm_limit(BuckCcmState *s, const BuckCcmGains *g, float v_ref_v, float v_out_v, float i_a);

/** Engage the limit with its reference at V_out (a CCM entry below V_ref with a limit set): v_lim then rises
 *  at kl (I_lim - I) per buck_ccm_limit call, and the voltage integrator keeps running (s->ramp) until the
 *  current first reaches the limit or the limit hands back.  Nothing if V_out >= V_ref. */
void buck_ccm_limit_from(BuckCcmState *s, float v_ref_v, float v_out_v);

/** Slew the limit from the present current (2026-11-13, a CCM entry into a battery): with g->slew_a_s > 0
 *  buck_ccm_limit acts on ilim_slew_a, which starts here at i_a and moves toward ilim_a at slew_a_s (up; down
 *  per BUCK_CCM_SLEW_DOWN), as it does after any step of ilim_a; while it climbs the voltage integrator keeps
 *  running (as in the entry ramp).  slew_a_s <= 0 or ilim_a <= 0 drop the history.  Call after
 *  buck_ccm_limit_from. */
void buck_ccm_limit_slew_from(BuckCcmState *s, float i_a);

/** Open-loop entry window (2026-11-13, Dan): from a CCM entry for a few PID cycles the law sees V_out as
 *  latched here, not as measured, and u holds, so the duty is the entry's guess (V_out at the entry plus u0)
 *  with only the V_in feedforward live: the law never acts on a reading taken across the mode change.  The
 *  caller holds the current limit's state meanwhile.  Call after buck_ccm_reset. */
void buck_ccm_blind_begin(BuckCcmState *s, float v_out_v);

/** End the window: s->v_cmd_v and s->limiting already hold the reference the closed loop starts on (the
 *  caller re-seats the limit at the measured V_out); u takes up the difference between the window's reference
 *  term and the new one at v_out_v, so the first closed-loop duty equals the window's (bumpless).  boost
 *  selects boost_ccm_update's law (n in output volts), else buck_ccm_update's. */
void buck_ccm_blind_end(BuckCcmState *s, const BuckCcmGains *g, const BuckCcmTimingCfg *c, bool boost,
                        float v_out_v);

/** One update of the voltage law, every dt_s, on s->v_cmd_v: returns the Q1
 *  on-time [ns] and sets s->t_on_ticks, clamped; at a clamp the integrator
 *  tracks the value that reaches it (no wind-up), and it holds while the
 *  limit is active, except in an entry ramp (s->ramp). */
uint32_t buck_ccm_update(BuckCcmState *s, const BuckCcmGains *g, const BuckCcmTimingCfg *c,
                         float v_out_v, float v_in_v);
/* With kff_l or kff_r set, the caller puts the output current in s->i_out_a
 * before each update: the duty adds kff_l dI_out/dt + kff_r I_out, so the
 * inductor is driven toward a load step as the step is measured, before
 * V_out has moved (feedforward: it does not enter the loop gain). */

/** Reset the law's state for an entry: integrator u0, no limit, v_cmd = V_ref. */
void buck_ccm_reset(BuckCcmState *s, float u0_v, float v_ref_v, float v_out_v);

/** Inductor ripple p-p [A] for a Q1 on-time: (V_in - V_out) t_on / L. */
float buck_ccm_ripple_a(float v_in_v, float v_out_v, uint32_t t_on_ns, float l_h);

/** Average inductor current from the average of a sensor that clips at 0
 *  (IL_MON's INA281 is unidirectional): a triangle of p-p ripple_a sampled
 *  at evenly spread phases is uniform over [I - ripple/2, I + ripple/2], so
 *  the clipped mean is m = (I + ripple/2)^2 / (2 ripple) while the valley is
 *  below 0, and m = I once it is not.  Returns I (down to -ripple/2). */
float buck_ccm_unclip_a(float m_a, float ripple_a);

/* ---------------------------------------------------------------------------
 * Boost forced CCM (plans/regulation-strategy.md 3.5), 200 kHz: the refresh
 * interval is the switching period.  Legs, all edges in one Timer A/B period:
 *   Q4 (TB2)  on at the period start (Timer B period), off at Timer B CMP2
 *             (the on-time, at least pulse_start_ns)
 *   Q3 (TB1)  the rectifier: on one dead time after Q4 (Timer B CMP3), off
 *             one dead time before the period ends (Timer B CMP4)
 *   Q1 (TA1)  held on: off at the period start (Timer A period), on again at
 *             Timer A CMP4 = refresh + 2 dead times
 *   Q2 (TA2)  Q1's bootstrap refresh: Timer A CMP2 (one dead time) to CMP3,
 *             inside Q4's on-time, so L1 sees 0 V for refresh_ns
 * Duty law, once per PID cycle (volt-second balance:
 * V_in (T - t_refresh) = V_out (T - t_on); u carries the losses):
 *   t_on = T (1 - V_in (1 - r) / (V_ref + kp e + u)),   u += ki e dt
 * The plant from u to V_out is unity at DC, as in buck; the L-C pole moves to
 * (1 - D) / (2 pi sqrt(L C)) and a RHP zero sits at (1 - D)^2 R / (2 pi L)
 * (plans/scripts/ccm_bb.py: 34 kHz or more at 10-28 V, ki 3142 keeps 77 deg).
 * The current limit (buck_ccm_limit) is shared: it lowers v_cmd, which in
 * boost cannot go below V_in (1 - r) / (1 - D_min).
 * -------------------------------------------------------------------------*/
typedef struct
{
    uint32_t a_cmp2;   /**< Q2 on (Q1 went off at the period start) */
    uint32_t a_cmp3;   /**< Q2 off                                  */
    uint32_t a_cmp4;   /**< Q1 on                                   */
    uint32_t b_cmp2;   /**< Q4 off                                  */
    uint32_t b_cmp3;   /**< Q3 on                                   */
    uint32_t b_cmp4;   /**< Q3 off                                  */
    uint32_t t_on_ns;  /**< Q4 on-time programmed                   */
} BoostCcmTiming;

/** Longest boost duty the law commands (V_out up to 1/(1-0.75) = 4 V_in). */
#define BOOST_CCM_MAX_DUTY 0.75f

/** Shortest Q4 pulse: the refresh plus both dead times plus a margin
 *  (cfg->pulse_start_ns, which ccm_timing_cfg builds as exactly that). */
uint32_t boost_ccm_min_on_ns(const BuckCcmTimingCfg *c);
/** Longest Q4 pulse: Q3 on for min_q2_end_ns, a dead time each side, and
 *  never over BOOST_CCM_MAX_DUTY. */
uint32_t boost_ccm_max_on_ns(const BuckCcmTimingCfg *c);
/** True when the refresh interval is the period, every edge keeps its dead
 *  time and every compare is valid (dead time >= 18 ns: CMP2 = one dead time). */
bool boost_ccm_cfg_valid(const BuckCcmTimingCfg *c);
/** Band CCM (V_out about V_in): the boost legs with Q1's off window
 *  (refresh_ns + 2 dt, Q2 on inside it) widened to CCM_BAND_Q2_NS and Q4's
 *  pulse allowed to end inside it (pulse_start_ns, the shortest Q4 pulse, is
 *  then shorter than the window).  Volt-second balance holds either way:
 *  V_in (T - t_window) = V_out (T - t_on), so the boost law and timing
 *  apply unchanged; the shortest pulse reaches V_in (1 - r) / (1 - D_min),
 *  below V_in.  As boost_ccm_cfg_valid, without the Q4-covers-the-window
 *  rule; the shortest Q4 pulse must still be min_on_ns. */
bool band_ccm_cfg_valid(const BuckCcmTimingCfg *c);
/** Register values for a Q4 on-time in ticks (clamped). */
void boost_ccm_timing_ticks(const BuckCcmTimingCfg *c, uint32_t t_on_ticks, BoostCcmTiming *out);
/** Lowest V_out the boost law reaches (at the shortest pulse) for V_in [V]. */
float boost_ccm_v_min(const BuckCcmTimingCfg *c, float v_in_v);
/** Highest, at the longest pulse. */
float boost_ccm_v_max(const BuckCcmTimingCfg *c, float v_in_v);
/** The boost duty law (above): returns Q4's on-time [ns], sets s->t_on_ticks
 *  and s->clamp; the same integrator, limit and back-calculation rules as
 *  buck_ccm_update. */
uint32_t boost_ccm_update(BuckCcmState *s, const BuckCcmGains *g, const BuckCcmTimingCfg *c,
                          float v_out_v, float v_in_v);

/** The DCM loop's restart current at a CCM exit [mA].  The load is the lower of CCM's filtered current and its
 *  newest per-cycle reading: after a fast load drop the filter still holds the old load, and seeding DCM with it
 *  put 1.6 A into 13 mA and tripped SW_OVP (bench 2026-11-15, 15 V, Anker power bank).  With the handover, DCM's
 *  offset over the load goes on top: add_learned_ma (learned at the CCM entry; < 0 if not valid here), or
 *  add_table_ma when it is not valid or the load has dropped under half the filtered value (the learned offset
 *  belongs to the load CCM was entered at).  Without the handover the load is raised to at least floor_ma.  The
 *  result is within 0..i_max_ma. */
float buck_ccm_exit_seed_ma(float i_avg_ma, float i_newest_ma, bool handover, float add_learned_ma,
                            float add_table_ma, float floor_ma, float i_max_ma);

/* ---- Buck CCM peak current mode (plans/peak-current-mode.md, regulator.c step 6c) ----
 * COMP1 (IL_MON against DAC3 CH1) ends Q1 through EEV4.  The DAC is a falling sawtooth from the period start
 * (Timer E), so the level COMP1 meets at time t is reset - m_a t.  The IL_MON amplifier holds for ~1-1.7 us after
 * an SW2 step (measured with the AD8410A and a floating REF, bench 2026-11-22; not re-measured with REF driven
 * from PB1 since 2026-12-17), so Q4's refresh runs every second period: in that period COMP1 is blind and
 * Timer B CMP1 ends Q1 at the tracked on-time; in the other COMP1 does.  Q2 still turns on a dead time after the
 * CMP2 backstop (Timer C), so the backstop is the tracked on-time plus a margin, never a loose bound. */
typedef struct
{
    float    i_thr_a;        /**< COMP1's level at the predicted trip (A, before the clamp: clamped)  */
    float    m_a_a_per_us;   /**< compensation slope                                                   */
    float    reset_a;        /**< the ramp's start, A above IL_MON's zero                              */
    uint32_t reset_counts;   /**< DAC3 STRSTDATA1, 0..4095                                             */
    uint32_t step_12p4;      /**< DAC3 STINCDATA1 per Timer E step, 12.4 fixed point                   */
} PcmcCcmCmd;

/** Average-current command -> COMP1 sawtooth.  i_thr = i_cmd + m1 t_on / 2 - m1 tau (average = peak - half the
 *  ripple; tau is the sense-to-gate delay), at most i_thr_max_a.  m_a = 1.25 max(0, (m2 - m1) / 2), plus 0.1 m2
 *  above D = 0.45 (m1 = (V_in - V_out) / L, m2 = V_out / L), and at least ma_min_frac m2.  reset = i_thr + m_a (t_q1 + t_ramp): t_q1 is Q1's
 *  turn-on after the period start, where the ramp starts, and t_ramp the on-time at which the ramp is at i_thr.  zero_counts and counts_per_a are IL_MON's scale in
 *  DAC codes; step_ns the time per sawtooth step. */
void pcmc_ccm_command(float i_cmd_a, float v_in_v, float v_out_v, float l_h, uint32_t t_q1_ns, uint32_t t_on_ns,
                      uint32_t tau_ns, float i_thr_max_a, float zero_counts, float counts_per_a, uint32_t step_ns,
                      float ma_min_frac, uint32_t t_ramp_ns, PcmcCcmCmd *out);

/** pcmc_ccm_command in two halves: what depends on V_in, V_out, the on-times and the tunables (prep, when they
 *  move), and the per-cycle part from the command (apply).  pcmc_ccm_command is prep then apply. */
typedef struct
{
    float thr_add_a;      /**< i_thr - i_cmd: m1 t_on / 2 - m1 tau          */
    float i_thr_max_a;
    float ma;             /**< compensation slope before the DAC-range cap [A/s] */
    float t_r;            /**< t_q1 + t_ramp [s]                             */
    float reset_max_a;    /**< the ramp's highest start                      */
    float zero_counts;
    float counts_per_a;
    float step_scale;     /**< DAC 12.4 step per A/s of slope                */
} PcmcCcmPrep;
void pcmc_ccm_prep(float v_in_v, float v_out_v, float l_h, uint32_t t_q1_ns, uint32_t t_on_ns, uint32_t tau_ns,
                   float i_thr_max_a, float zero_counts, float counts_per_a, uint32_t step_ns, float ma_min_frac,
                   uint32_t t_ramp_ns, PcmcCcmPrep *p);
void pcmc_ccm_apply(const PcmcCcmPrep *p, float i_cmd_a, PcmcCcmCmd *out);

/** Q1's on-time from Timer B's CPT1 of TA1's reset (cpt_b).  Timer B's period is n per (n >= 2, Q4's refresh every
 *  n periods) and the refresh period is its first, so the count says which period the pulse was in, whenever it is
 *  read.  a4 is Q1's turn-on and bs the CMP2 backstop as Timer A compare values.  Returns true, with the on-time in
 *  ticks and whether the backstop ended it, only for a pulse in periods 2..n (no refresh) inside [a4, bs]. */
bool pcmc_ccm_capture(uint32_t cpt_b, uint32_t per, uint32_t n, uint32_t a4, uint32_t bs, uint32_t *t_on_ticks,
                      bool *at_backstop);

/** The tracked on-time (the refresh period's pulse, TIMEVNT1): a quarter of the way to each measurement, either
 *  way.  The refresh pulse copies it, and the comparator's pulse then settles at 2 t_ss - track (volt-seconds over
 *  the pair), so a full copy would swing the error sign each sample forever and a ratchet (up at once, down slowly)
 *  ran away on the bench (2026-11-22, SW_OVP at 12 V); a quarter halves it per sample. */
uint32_t pcmc_ccm_track(uint32_t track_ticks, uint32_t meas_ticks);

/** The CMP2 backstop's on-time: the track plus the larger of margin_ticks and track / 8, room for the
 *  comparator's pulse to settle away from the track. */
uint32_t pcmc_ccm_backstop(uint32_t track_ticks, uint32_t margin_ticks);

/** Mode 3 in DCM: where Q4's refresh goes in the last period of Timer B, so IL_MON's hold-off after its SW2 steps
 *  is over before the next pulse and every pulse ends on COMP1 (no blind refresh period).  The refresh is Q3 off at
 *  start - dt, Q4 on from start to start + refresh_ns, Q3 on at start + refresh_ns + dt.  It must begin after L1's
 *  current is back at 0 (zero_ns, plus guard_ns) and end holdoff_ns before the next Q1 turn-on (period_ns +
 *  q1_on_ns); it sits in the middle of that window.  Moving there needs hyst_ns of room, staying (was_tail) any.
 *  Returns the start in ns after the period start, or 0: no room, the refresh stays at the period start. */
uint32_t pcmc_de_tail_refresh_ns(uint32_t period_ns, uint32_t q1_on_ns, uint32_t zero_ns, uint32_t refresh_ns,
                                 uint32_t dt_ns, uint32_t holdoff_ns, uint32_t guard_ns, uint32_t hyst_ns,
                                 bool was_tail);

/** Mode 3: pcmc_ccm_capture, and with first_clean (the refresh in the tail, so COMP1 ends the first period's
 *  pulse too) a capture in Timer B's first period counts as well. */
bool pcmc_de_capture(uint32_t cpt_b, uint32_t per, uint32_t n, bool first_clean, uint32_t a4, uint32_t bs,
                     uint32_t *t_on_ticks, bool *at_backstop);

/** Mode 3's measurement state (bench 2026-12-06, SW_OVP at 21 V: a pulse the CMP2 backstop ended was taken for the
 *  on-time COMP1 measured, so the next backstop sat 1/8 past it, and so on up to the longest on-time; that on-time also
 *  classed the period CCM, Q2 ran synchronous into a DCM load and V_out fell 2 V, then rose to 0.93 V_in).
 *  ton: the on-time COMP1 last ended; track: pcmc_ccm_track of those (the blind period's pulse); open: how far the
 *  backstop has opened past ton's margin on backstop-ended pulses since (so COMP1 can take a longer pulse after a load
 *  step), one step per such pulse.  A COMP1 capture closes it again. */
typedef struct
{
    uint32_t ton;
    uint32_t track;
    uint32_t open;
} PcmcDeMeas;
void pcmc_de_measure(PcmcDeMeas *m, uint32_t meas_ticks, bool at_backstop, uint32_t step_ticks);

/** The longest on-time the command allows: L1 from 0 A to COMP1's threshold plus allow_a at the measured slope
 *  (V_in - V_out) / L, in Timer A ticks.  From 0 A it bounds DCM's pulse and CCM's (whose valley is over 0) alike, so a
 *  backstop under it keeps the pulse with the command whether COMP1 trips or not.  UINT32_MAX (no bound): no threshold
 *  yet, or under 300 mV across L1. */
uint32_t pcmc_de_cap_ticks(float i_thr_a, uint32_t v_in_mv, uint32_t v_out_mv, float l_h, float allow_a);

/** Mode 3's edges from one measured on-time, all in Timer A ticks (fixed per run: PcmcDeEdgeCfg).  The CMP2
 *  backstop is the measured on-time plus pcmc_ccm_backstop's margin plus `open` (PcmcDeMeas), at most cap_ticks
 *  (pcmc_de_cap_ticks) and max_on.  The rest uses the shorter of the on-time and the backstop: a pulse is never
 *  longer than its backstop, and a model pulse too long would end Q2's window after L1's current is back at 0.  L1's
 *  current is back at 0 a volt-second discharge later, t_on (V_in - V_out) / V_out after Q1's turn-off; with that
 *  and the switch's dead time and SR margin inside the period it is DCM (so is a discharge past it while
 *  the average current is under half the ripple, l_nh / hyst_pct: bench 2026-12-06), and Q2's diode window ends at sr_frac_pct
 *  of the discharge less sr_margin, if that leaves sr_window after Q2's turn-on (else 0: Q2 stays off). */
typedef struct
{
    uint32_t per;          /**< switching period              */
    uint32_t a4;           /**< Q1's turn-on                  */
    uint32_t min_on, max_on;
    uint32_t margin;       /**< backstop margin, least        */
    uint32_t dt;
    uint32_t sr_margin;
    uint32_t sr_window;
    uint32_t sr_frac_pct;
    uint32_t l_nh;         /**< L1, for the CCM current test (0: volt-seconds only) */
    uint32_t hyst_pct;     /**< the CCM current test's hysteresis, percent of half the ripple */
} PcmcDeEdgeCfg;
typedef struct
{
    uint32_t t_on;         /**< the on-time used: clamped to [min_on, max_on], at most the backstop's */
    uint32_t backstop;     /**< Timer A CMP2                                  */
    uint32_t zero;         /**< L1 at 0 A after the period start (UINT32_MAX: no discharge model) */
    bool     dcm;
    uint32_t q2_off;       /**< Timer C CMP3, 0 = no Q2 window                */
} PcmcDeEdges;
void pcmc_de_edges(const PcmcDeEdgeCfg *c, uint32_t t_on_ticks, uint32_t open_ticks, uint32_t cap_ticks,
                   uint32_t v_in_mv, uint32_t v_out_mv, int32_t i_avg_ma, bool was_ccm, PcmcDeEdges *e);

#ifdef __cplusplus
}
#endif

#endif /* BUCK_CCM_H */
