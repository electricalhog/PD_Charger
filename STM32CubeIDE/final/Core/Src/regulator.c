/**
 * @file    regulator.c
 * @brief   Buck-boost regulator state machine, HRTIM post-init, and ISRs
 *          (NLSpec §4–§13).
 *
 * This file owns:
 *   - System state machine (INIT/IDLE/RUNNING/FAULT) and mode (BUCK/BOOST)
 *   - HRTIM post-init configuration (fault levels, fault enable, compare regs)
 *   - Soft-start ramp logic
 *   - Mode selection and mode transition sequence
 *   - Software safety checks (OVP, UVP, V_in range, backstop count)
 *   - ISR bodies for TIM7 (PID), HRTIM Timer A period, HRTIM fault
 *   - Power-path GPIO sequencing
 *
 * ============================================================
 * HRTIM output naming conventions (§5.2, §5.3, §3.6):
 *   CHA1 (PA8)  = Timer A Output 1 = input-side high-side FET (Q1)
 *   CHA2 (PA9)  = Timer A Output 2 = input-side low-side  FET (Q2, complementary)
 *   CHB1 (PA10) = Timer B Output 1 = output-side high-side FET (Q3)
 *   CHB2 (PA11) = Timer B Output 2 = output-side low-side  FET (Q4, complementary)
 *
 * Buck mode:  Timer A switches (CHA1 Set=Period, Reset=EEV4|CMP2)
 *             Timer B static   (CHB1 Set=CMP3,   Reset=Period — bootstrap refresh)
 *
 * Boost mode: Timer B switches (CHB1 Set=EEV4|CMP2, Reset=Period)
 *             Timer A static   (CHA1 Set=CMP3,       Reset=Period — bootstrap refresh)
 *
 * Both timer Set/Reset sources are pre-configured by CubeMX (final.ioc,
 * confirmed v0.1.2i, §5.5).  No polarity swap is needed at mode transition.
 * ============================================================
 *
 * ============================================================
 * HRTIM compare register assignments (§10.3):
 *   CMP1xR — Blanking window end: EEV4 is masked until CMP1 fires.
 *             Timer A CMP1 = HRTIM_BLANKING_TICKS_BUCK  (buck active leg)
 *             Timer B CMP1 = HRTIM_BLANKING_TICKS_BOOST (boost active leg)
 *             Blanking filter: HRTIM_TIMEEVFLT_BLANKINGCMP1 (configured in IOC).
 *   CMP2xR — Hardware backstop: ends the charge phase if EEV4 has not fired.
 *             Both timers: MAX_ON_TIME_COUNTS.
 *             Active leg RST source (buck): HRTIM_OUTPUTRESET_TIMCMP2.
 *             Active leg SET source (boost): HRTIM_OUTPUTSET_TIMCMP2.
 *   CMP3xR — Bootstrap refresh end: static leg resumes HIGH after LOW pulse.
 *             Both timers: BOOTSTRAP_REFRESH_TICKS.
 *             Static leg SET source: HRTIM_OUTPUTSET_TIMCMP3.
 * ============================================================
 *
 * ============================================================
 * HRTIM register access (RM0440 §27):
 *   HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_A].SETx1R  = Timer A SET1R
 *   HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_A].RSTx1R  = Timer A RST1R
 *   HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_B].SETx1R  = Timer B SET1R
 *   HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_B].RSTx1R  = Timer B RST1R
 *   HRTIM1->sTimerxRegs[x].CMP1xR = Compare 1 (blanking end)
 *   HRTIM1->sTimerxRegs[x].CMP2xR = Compare 2 (backstop)
 *   HRTIM1->sTimerxRegs[x].CMP3xR = Compare 3 (bootstrap refresh pulse end)
 *   HRTIM1->sCommonRegs.OENR       = Output enable register
 *   HRTIM1->sCommonRegs.ODISR      = Output disable register
 * ============================================================
 */

#include "dbg_trig.h"
#include "regulator.h"
#include "regulator_config.h"
#include "pid_controller.h"
#include "buck_ccm.h"
#include "unified_control.h"
#include "slope_comp.h"
#include "adc_monitor.h"
#include "il_sense.h"
#include "pd_interface.h"
#include "debug_log.h"
#include "main.h"           /* hhrtim1, hdac3, htim6, htim7, hcomp1 handles */
#include "stm32g4xx_hal.h"
#include <string.h>         /* memset */
#include <math.h>           /* sqrtf: the current-command modulator (PID ISR step 6) */

/* CCM_FUNC: run from CCM SRAM (linker .ccmram, ccm_code_init in main.c). */
#define CCM_FUNC __attribute__((section(".ccmfunc")))

/* PC8 is OUTPUT_EN on the power board and ENABLE on the X-NUCLEO-SRC1M1
 * TCPP0203.  While the shield is stacked the PD stack owns the pin and holds
 * it high (pd_power.c); the regulator must not drop it.  */
#if OUTPUT_EN_SHARED_WITH_TCPP
#define OUTPUT_EN_WRITE(state) ((void)(state))
#else
#define OUTPUT_EN_WRITE(state) HAL_GPIO_WritePin(PIN_OUTPUT_EN_PORT, PIN_OUTPUT_EN_PIN, (state))
#endif

/* OUTPUT_DIS discharges VBUS after the output switch.  In the battery-load
 * build (BATTERY_LOAD, regulator_config.h) a pack sits there and the
 * discharge would short it, so it is never asserted.                      */
#if defined(BATTERY_LOAD) && (BATTERY_LOAD)
#define BATTERY 1u
#define OUTPUT_DIS_WRITE(state) \
    ((void)(state), HAL_GPIO_WritePin(PIN_OUTPUT_DIS_PORT, PIN_OUTPUT_DIS_PIN, GPIO_PIN_RESET))
#else
#define BATTERY 0u
#define OUTPUT_DIS_WRITE(state) HAL_GPIO_WritePin(PIN_OUTPUT_DIS_PORT, PIN_OUTPUT_DIS_PIN, (state))
#endif

/* Outputs of the buck switching leg (Timer A).  Both outputs are always
 * enabled: with SYNC_RECT_ENABLED 0 the low side (TA2, Q2) carries the
 * bootstrap refresh pulse at the start of each period, plus the predictive
 * rectifier when regulator_sr_enable is 1 (see regulator_config.h).      */
#define HRTIM_BUCK_SWITCHING_OUTPUTS (HRTIM_OUTPUT_TA1 | HRTIM_OUTPUT_TA2)
#if SYNC_RECT_ENABLED
#define HRTIM_BOOST_SWITCHING_OUTPUTS (HRTIM_OUTPUT_TB1 | HRTIM_OUTPUT_TB2)
#else
/* Diode emulation on the output leg (2026-09-28, run 31).  Timer B drives
 * TB2 (Q4, the boost charge switch) as the dead-time complement of TB1, so
 * with TB1 (Q3) enabled the leg is forced CCM: at no load the inductor
 * current reverses through Q3 every period and V_out is pinned at
 * V_in / (1 - D) by the backstop (run 30: 26.7 V at 600 ns, the loop railed
 * at 28 V).  With TB1 never enabled Q3 conducts only in reverse, the leg is
 * DCM, and the same pulse skipping and on-time control as buck apply.  The
 * dead-time generator keeps producing TB2 from TB1's internal waveform
 * while the TB1 pin is disabled; that is checked on the scope (SW2 low for
 * t_on each period), not assumed.  Q3's bootstrap refreshes while Q4 is on. */
#define HRTIM_BOOST_SWITCHING_OUTPUTS (HRTIM_OUTPUT_TB2)
#endif

/* =========================================================================
 * V_out sensing and pulse skipping (2026-09-28 evening)
 *
 * ADC1 converts its four channels once per switching period, triggered by
 * HRTIM ADC trigger 1 on master compare 1 so that VD_MON's sample ends
 * ADC_VD_SAMPLE_END_NS into the period, after the pulse and the inductor
 * discharge at every operating point swept (they end by about 2.5 us), and
 * before the next period's refresh edge.  DMA fills a ring of
 * ADC1_DMA_SCANS scans (adc_monitor.h).
 *
 * This replaced a free-running scan (9.9 us, two periods, landing at any
 * phase of the ringing) read by a 200 kHz Timer A ISR that estimated V_out
 * with a pulse-credit slew limiter and decided pulse skipping in software.
 * That ISR was 24 % of the CPU (bu profile), and the estimator needed three
 * rounds of rules against glitch runs (runs 10 to 38 and this evening: pairs,
 * staircases, a real overshoot it held off).
 *
 * Pulse skipping is ADC1 analog watchdog 1 on VD_MON, confirmed in its ISR
 * over AWD_FILTER_SAMPLES consecutive samples (the hardware filter does not
 * work with a multi-channel scan, adc_monitor.h): while pulsing the window
 * is [0, on], while skipping [off, 4095], so regulator_adc1_awd_isr runs only
 * when V_out crosses the band.  The PID ISR moves the window with the
 * setpoint.  V_out for the PID, soft-start, OVP/UVP and the debug log is the
 * trimmed mean of the last VOUT_MEDIAN_SAMPLES samples (highest and lowest dropped).
 * =========================================================================*/

/** 1 while the charge pulses are held off (V_out above the band); written
 *  by regulator_adc1_awd_isr.                                             */
volatile uint8_t regulator_pulses_skipped = 0u;

/** Skip band in raw VD_MON counts: skip above `on`, resume below `off`.
 *  Written by the PID ISR from the effective (soft-start) setpoint.       */
volatile uint16_t regulator_skip_raw_threshold = 0xFFFu;
volatile uint16_t regulator_skip_off_raw       = 0xFFFu;

/** Skip transitions (both directions) since start, and watchdog interrupts
 *  the software filter rejected (single out-of-window samples); telemetry. */
volatile uint32_t regulator_skip_events = 0u;
volatile uint32_t regulator_awd_rejected = 0u;

/** CCM over-voltage cut (CCM_OV_CUT_*, regulator_config.h): enable and
 *  samples (trimmed-mean window) live over SWD; the watchdog's CCM threshold
 *  in raw VD_MON counts (written by the PID ISR, step 7b); cuts since start,
 *  and the trimmed mean that made the last one, in mV.  ccm_ov_cut_pending: set by the
 *  watchdog ISR, the PID ISR's next CCM check leaves CCM on it.           */
volatile uint8_t  regulator_ccm_ov_cut_enable  = CCM_OV_CUT_ENABLE_DEFAULT;
volatile uint8_t  regulator_ccm_ov_cut_samples = CCM_OV_CUT_SAMPLES;
volatile uint16_t regulator_ccm_ov_raw         = 0xFFFu;
volatile uint32_t regulator_ccm_ov_cuts        = 0u;
volatile uint16_t regulator_ccm_ov_cut_mv      = 0u;
static volatile uint8_t ccm_ov_cut_pending     = 0u;
_Static_assert(CCM_OV_CUT_SAMPLES >= 3u && CCM_OV_CUT_SAMPLES <= 8u, "CCM_OV_CUT_SAMPLES 3..8");

/** The CCM cut's mode: boost only (2026-12-14).  skip_outputs there turns
 *  off Q4 and Q3, every switch that could carry L1's current backwards.
 *  Not buck (Q2's rectifier stays).  Not buck-boost: VD_MON reads high
 *  there (24 V in, 28 V out: the trimmed mean 29.0 V with the output at
 *  ~28.3 V, 196 false cuts and 4 V p-p; 12 V in, 15 V out likewise with
 *  the 2-sample filter), and the release overshoot the cut exists for is a
 *  boost one. */
static inline bool ccm_ov_cut_mode(RegulatorMode mode)
{
    return mode == REGULATOR_MODE_BOOST;
}

/** V_out in raw counts (trimmed mean), as the PID ISR last computed it.  */
volatile uint16_t regulator_vout_est_raw = 0u;

/** The skip band sits max(PULSE_SKIP_ABOVE_MV, setpoint * this / 1000)
 *  above the setpoint (runtime-tunable).  At +200 mV with the 330 ohm load
 *  (2026-09-28 evening, correct 200 kHz sampling) V_out swung 27.4 to 28.4 V
 *  around a 27.9 V mean: the band clipped the top, the PID saw a lasting
 *  positive error and sat at the peak limit, and the converter burst at
 *  about 9 kHz (audible) whatever kp.  With the band clear of the ripple the
 *  PID shrinks the pulses until they come every period: at 28 V, 1.5 % gave
 *  V_out sd 32 mV and 27 skip transitions/s, 3 % 56 mV and 7/s, 5 % 66 mV
 *  (sd was 272 mV and 17 500/s at +200 mV).                              */
volatile uint16_t regulator_skip_above_permille = SKIP_ABOVE_PERMILLE_DEFAULT;
_Static_assert(SKIP_ABOVE_PERMILLE_DEFAULT < (OVP_RELATIVE_PCT - 100u) * 10u / 2u,
               "skip band must stay well under the relative OVP");

/** Hysteresis on the skip decision, raw counts (3 counts is 57 mV).      */
#define SKIP_HYSTERESIS_RAW 3u

/** Bench alignment snapshot (mailbox SNAPSHOT): the VD_MON ring frozen at
 *  the marker, oldest first, and the PID cycles the pulses stay held off
 *  (the marker on SW2 the scope triggers on).                              */
volatile uint16_t regulator_snapshot_trace[ADC1_DMA_SCANS];
static volatile uint8_t snapshot_hold_cycles = 0u;
volatile uint8_t  regulator_adc_per_pid[16];
volatile uint32_t regulator_adc_per_pid_idx = 0u;
extern ADC_HandleTypeDef hadc1;
#define SNAPSHOT_HOLD_PID_CYCLES 2u   /* 100 us without pulses */

/** The last ADC1_DMA_SCANS VD_MON samples (one per period, oldest first),
 *  frozen when a software fault latches (the DMA ring keeps running).     */
volatile uint16_t regulator_fault_trace[ADC1_DMA_SCANS];

/** Regulator trace (regulator.h, mailbox TRACE_ARM): one sample per PID cycle,
 *  frozen `post` samples after the trigger.  20 kB of SRAM.                */
volatile RegulatorTraceSample regulator_trace[REGULATOR_TRACE_LEN];
volatile RegulatorTraceCtl    regulator_trace_ctl = {0};
/** Step 6: the on-time hit its window limit this cycle (trace flag, trigger). */
static volatile bool trace_at_limit = false;
/** Set by SWITCH_PULSE as it opens the switch; the trace's SWITCH trigger.  */
static volatile bool trace_switch_event = false;
static uint32_t trace_last_mode = 0xFFFFFFFFu;   /* TRIG_MODE: the mode the cycle before (none at arm) */
static uint32_t trace_run_cycles = 0u;           /* TRIG_AFTER: PID cycles since the start */
static bool     trace_sweep_turn = false;        /* TRIG_SWEEP: the sweep turned this cycle */
/** SWITCH_PULSE: open, waiting for TIM4 to reconnect; step 4c holds off.  */
static volatile bool switch_pulse_active = false;
/** SWITCH_PULSE: DWT->CYCCNT when OUTPUT_EN went low.                     */
static volatile uint32_t switch_pulse_t0 = 0u;
/** SWITCH_PULSE: longest open time [us]; the PD layer reports V_out for up
 *  to PD_VBUS_DISCHARGE_MS (100) after the switch opens, so stay well inside
 *  it.  TIM4 (16 bit, 1 us ticks) times it, so the open time does not snap
 *  to the 50 us PID cycle.                                                 */
#define SWITCH_PULSE_MAX_US 50000u
#define SWITCH_PULSE_TIM_PSC ((SYSCLK_HZ / 1000000UL) - 1u)   /* 1 MHz ticks */

/* Boost starts (2026-09-28, runs 32 and 33).  Starting boost directly turns
 * Q1, the input leg's static switch, fully on into an empty output: V_in
 * steps across L1 and C_out, the tank rings toward 2 * V_in, and Q3's
 * reverse conduction holds the peak (run 33: 0, 1.0, 8.6, then 38 V within
 * 25 us).  Since 2026-10-12 the regulator never enters boost unless V_out
 * is already above V_in + BB_ABOVE_VIN_MV (determine_mode_from_voltages):
 * buck-boost carries the output across V_in, which replaced the buck
 * precharge that used to stand in for it.                                 */

/** PID cycles in a row with V_in outside the mode's range (see the V_in
 *  range check in software_safety_checks_pass). */
#define VIN_RANGE_PERSIST_CYCLES 20u   /* 1 ms at 20 kHz */
static uint16_t vin_range_cycles = 0u;

/* What the software safety check saw when it last latched a fault, for the
 * bench (2026-09-28, run 34: SW_OVP with the estimate at 31.2 V while the
 * period trace and debug log up to the fault read 29.1 V).  u32 each:
 * v_out_mv (the median), v_in_mv, the newest raw VD_MON sample, the median
 * in raw counts, the setpoint passed, skip transitions so far.           */
volatile uint32_t regulator_fault_snapshot[6] = {0u};
/* Hand-over ring (bench 2026-12-06: SW_OVP on mode 0 CCM <-> mode 3): per PID cycle, after step 6's writes, the
 * edges as written and the path that wrote them; frozen by enter_fault (write regulator_hx_frozen 0 to re-arm).
 * Words: 0 flags (bit 0-1 path: 0 DCM, 1 duty law, 2 mode 3, 3 modes 1/2; 2 ccm_active; 3 enter; 4 exit;
 * 5 capture; 6 backstop hit; 7 redo; 8 skip; 16-31 uwTick), 1 V_out | V_in << 16, 2 TA CMP4 | TA CMP2 << 16,
 * 3 TC CMP2 | TC CMP3 << 16, 4 TA RSTx1R, 5 DAC reset | DAC step << 16, 6 i_cmd | CCM i_avg << 16 (mA, signed),
 * 7 TC CMP4 | Timer B CPT1 (newest) << 16, 8 HRTIM output status (OENR read) | TB PER << 16.  Off at boot. */
#define REGULATOR_HX_LEN 64u
volatile uint32_t regulator_hx[REGULATOR_HX_LEN][9];
volatile uint32_t regulator_hx_index  = 0u;   /* the next slot */
volatile uint8_t  regulator_hx_frozen = 1u;   /* off at boot (1.6 us of PID ISR): write 0 to arm */
volatile uint8_t  regulator_hx_freeze_after = 0u;   /* nonzero: freeze this many cycles after peak mode starts */
static uint8_t    hx_countdown = 0u;
static bool       hx_pk_was    = false;
static uint32_t   hx_m3_flags = 0u;           /* peak_mode_de_cycle's capture / hit / redo bits this cycle */


/* External peripheral handles declared in main.c */
extern HRTIM_HandleTypeDef  hhrtim1;
extern DAC_HandleTypeDef    hdac3;
extern TIM_HandleTypeDef    htim7;
extern COMP_HandleTypeDef   hcomp1;

/* =========================================================================
 * HRTIM convenience bit definitions
 *
 * These bit positions follow RM0440 §27.5.x.  CMSIS (stm32g474xx.h) defines
 * HRTIM_SET1R_CMPx and HRTIM_RST1R_CMPx directly; fallback defines are
 * provided below for each used compare unit in case the header is absent.
 * =========================================================================*/


/* Compare 1 (CMP1): blanking window end.  Bit 3 in SET1R/RST1R. */
#ifndef HRTIM_RST1R_CMP1
#define HRTIM_RST1R_CMP1   (1UL << 3)
#endif
#ifndef HRTIM_SET1R_CMP1
#define HRTIM_SET1R_CMP1   (1UL << 3)
#endif

/* Compare 2 (CMP2): hardware backstop.  Bit 4 in SET1R/RST1R. */
#ifndef HRTIM_RST1R_CMP2
#define HRTIM_RST1R_CMP2   (1UL << 4)
#endif
#ifndef HRTIM_SET1R_CMP2
#define HRTIM_SET1R_CMP2   (1UL << 4)
#endif

/* Compare 3 (CMP3): bootstrap refresh end.  Bit 5 in SET1R/RST1R. */
#ifndef HRTIM_RST1R_CMP3
#define HRTIM_RST1R_CMP3   (1UL << 5)
#endif
#ifndef HRTIM_SET1R_CMP3
#define HRTIM_SET1R_CMP3   (1UL << 5)
#endif

/* =========================================================================
 * State machine variables
 * =========================================================================*/

/** Current FSM state — written from ISR and API; aligned 32-bit enum. */
static volatile RegulatorState regulator_state = REGULATOR_STATE_INIT;

/** Current operating mode */
static volatile RegulatorMode  regulator_mode  = REGULATOR_MODE_BUCK;

/* =========================================================================
 * Runtime-mutable parameter definitions (extern in regulator.h)
 * =========================================================================*/

/* kp is DAC counts per mV of error.  1.0 (3.2 A of peak current per volt)
 * was about 16 times too much for the plant: with 40 uF of output
 * capacitance one PID period of 1 A average moves V_out by 1.25 V, so the
 * loop gain per step was about 4 and every correction overshot (bench,
 * 2026-09-27, run 1).  0.05 gives a loop gain per step near 0.2 with the
 * nominal capacitance and 0.4 if the ceramics derate to half.           */
/* Run 3 (2026-09-27, 24 V in, no load): with no load the output settles
 * within one PID period, so the plant is nearly memoryless with about
 * 12 mV of V_out per DAC count.  kp 0.05 and ki 400 gave a loop that
 * alternated every sample and grew.  kp 0.01 and ki 300 put the discrete
 * poles near 0.84 and -0.14 for that gain.                                */
/* Runs 3 to 18 were tuned against a plant that did not exist: Q1 was
 * conducting as a resistor (regulator_config.h, SYNC_RECT_ENABLED), so the
 * DAC had no effect and the integrator did all the work.  Runs 19 to 22 had
 * the PID railed at PID_OUTPUT_MAX because the skip band sat at the
 * setpoint (regulator_config.h, PULSE_SKIP_ABOVE_MV).  Run 23 (2026-09-28,
 * 24 V in, 33 ohm load, 5 V) is the first with the DAC in charge: kp 0.2,
 * ki 300 alternated every PID period, DAC 30 to 160 counts against V_out
 * 4.7 to 5.3 V, so the plant near the minimum pulse is about 4.6 mV of
 * V_out per DAC count per PID period (the 1 mV estimated from the ideal
 * ramp was low by the trip-delay overshoot and the real decay time), and
 * kp 0.2 was a loop gain per step near 1.  Runs 25 and 26 then showed that
 * the DAC only reached the pulses below about 150 mV of threshold, so that
 * plant was the skip band, not the DAC.  With the on-time computed from the
 * peak command (PID ISR step 6b) the plant is dQ/dI_pk = I_pk * L *
 * (1/(V_in - V_out) + 1/(V_out + V_sd)) per pulse, ten pulses per PID
 * period, on about 19 uF (measured from the no-pulse decay at 232 mA, run
 * 26): at the 1.6 A a 232 mA load needs at 5 V that is 2.5 mV of V_out per
 * DAC count per PID period.  kp 0.1 is a loop gain per step of 0.25; ki
 * 300 (0.015 counts per mV per step) is a 1.3 ms integrator time constant
 * against it.                                                             */
/* Since 2026-10-12 the loop commands output current (PID ISR step 5) and
 * its gains follow from the capacitance on the output, every cycle (step 2,
 * regulator_config.h LOOP_CROSSOVER_HZ): pid_kp [mA/mV] and pid_ki
 * [mA/(mV s)] report the values in use, and writing them has no effect.
 * Tune regulator_loop_fc_hz and regulator_c_int_uf / regulator_c_ext_uf.
 * The notes above are the history of the peak-current loop it replaced.   */
float   pid_kp = 0.0f;
float   pid_ki = 0.0f;
float   pid_kd = 0.0f;
volatile float regulator_loop_fc_hz = LOOP_CROSSOVER_HZ;
/** The crossover in peak current mode as the only mode (PCMC_CCM_ONLY), while CCM runs. */
volatile float regulator_pcmc_loop_fc_hz = PCMC_LOOP_CROSSOVER_HZ;
volatile float regulator_c_int_uf   = LOOP_C_INT_UF;
volatile float regulator_c_ext_uf   = LOOP_C_EXT_UF;

/** Loop telemetry (steps 5 and 6): the average output-current command, the
 *  peak current it asks of this mode, and the most this mode can deliver at
 *  the present operating point (the command's ceiling).                    */
volatile float regulator_i_cmd_ma = 0.0f;
volatile float regulator_i_pk_ma  = 0.0f;
volatile float regulator_i_max_ma = 0.0f;

/** Charge-pulse on-time commanded this PID period, ns (DCM, every mode). */
volatile uint16_t regulator_on_time_ns = 0u;

uint8_t max_consecutive_backstops          = (uint8_t)MAX_CONSECUTIVE_BACKSTOPS_DEFAULT;
uint8_t pid_integrator_reset_threshold_pct = 20u;

volatile bool regulator_integrator_reset_requested = false;

/* =========================================================================
 * Status / telemetry definitions (extern in regulator.h)
 * =========================================================================*/

RegulatorFaultSource regulator_last_fault_source    = REGULATOR_FAULT_NONE;
volatile uint32_t    regulator_fault_tick_ms         = 0u;
volatile uint32_t    regulator_start_low_vin_count   = 0u;
volatile uint32_t    regulator_start_low_vin_mv      = 0u;
volatile uint32_t    regulator_start_tim_fail_count  = 0u;
volatile uint32_t    regulator_battery_ceiling_mv    = 0u;
volatile uint32_t    regulator_battery_pack_mv       = 0u;
volatile uint32_t    regulator_battery_keepalive     = 0u;
volatile uint32_t    regulator_battery_vin_start_mv  = 0u;
volatile uint32_t    regulator_battery_keepalive_stops = 0u;
#if BATTERY
static uint32_t battery_ka_last         = 0u;   /* keepalive value last seen     */
static uint32_t battery_ka_cycles       = 0u;   /* PID cycles since it changed   */
static uint8_t  battery_vin_rise_cycles = 0u;
#endif
RegulatorDebugMailbox regulator_debug                = {0};
volatile bool        regulator_bench_pwm_active      = false;

/* Timer A/B set/reset sources saved while bench PWM strips EEV4 from them. */
static uint32_t bench_saved_set_rst[4];
volatile uint16_t    regulator_pid_output_dac_counts = 0u;

/* Peak current mode, DCM (plans/peak-current-mode.md).  regulator_pcmc_dcm:
 * 1 = COMP1 ends each DCM pulse at I_pk - m1 * regulator_pcmc_delay_ns, CMP2
 * is a backstop; 0 = the on-time ends it (COMP1 at PEAK_PROTECT only).
 * Change at IDLE or running: it applies per PID cycle. */
volatile uint8_t     regulator_pcmc_dcm        = PCMC_DCM_DEFAULT;
volatile uint16_t    regulator_pcmc_delay_ns   = PCMC_DELAY_NS;
volatile uint8_t     regulator_pcmc_active     = 0u;   /* this cycle used COMP1 */
volatile uint16_t    regulator_pcmc_dac_counts = 0u;   /* its threshold */
volatile uint16_t    regulator_pcmc_backstop_ns = 0u;  /* CMP2 after the pulse start */
/* Timer E captures (ns after the pulse start, last period): TA1 reset (Q1's
 * gate command ended) and the last EEV4 (COMP1) rising edge, unblanked. */
volatile uint16_t    regulator_pcmc_q1_off_ns  = 0u;
volatile uint16_t    regulator_pcmc_trip_ns    = 0u;
volatile int32_t     regulator_pid_error_mv          = 0;
/* Peak current mode, buck CCM (step 6c, buck_ccm.h pcmc_ccm_*): switch,
 * backstop margin, and telemetry (active this cycle, tracked and last
 * measured on-time, COMP1's level at the trip, the sawtooth step, valid
 * captures and those the backstop ended). */
volatile uint8_t     regulator_pcmc_ccm            = PCMC_CCM_DEFAULT;
/* Bench: a triangle sweep of the target between regulator_sweep_lo_mv and
 * regulator_sweep_hi_mv at regulator_sweep_rate_mv_s (0 = off; at most the
 * setpoint slew, step 4a), once the output switch is closed, or with
 * regulator_output_hold_open set, once soft-start is done (the switch then
 * stays open: no load).  Battery build: at most the ceiling.  Telemetry:
 * the swept target and the turnarounds. */
volatile uint32_t    regulator_sweep_lo_mv         = 0u;
volatile uint32_t    regulator_sweep_hi_mv         = 0u;
volatile uint32_t    regulator_sweep_rate_mv_s     = 0u;
volatile uint8_t     regulator_output_hold_open    = 0u;
volatile uint32_t    regulator_sweep_mv            = 0u;
volatile uint32_t    regulator_sweep_turns         = 0u;
static bool     sweep_on = false;
static bool     sweep_up = true;
static uint32_t sweep_uv = 0u;
volatile uint16_t    regulator_pcmc_ccm_margin_ns  = PCMC_CCM_MARGIN_NS;
volatile uint16_t    regulator_pcmc_ccm_delay_ns   = PCMC_CCM_DELAY_NS;
volatile uint16_t    regulator_pcmc_ccm_leb_max_ns = PCMC_CCM_LEB_MAX_NS;
/** Mode 2 waits for the output switch (PCMC_CCM_SWITCH_FIRST). */
volatile uint8_t     regulator_pcmc_ccm_switch_first = PCMC_CCM_SWITCH_FIRST;
/** Mode 2's entry seed below the measured current (PCMC_ENTRY_OFFSET_MA_PER_V). */
volatile uint16_t    regulator_pcmc_entry_offset_ma_per_v = PCMC_ENTRY_OFFSET_MA_PER_V;
volatile uint16_t    regulator_pcmc_de_min_on_ns  = PCMC_DE_MIN_ON_NS;
volatile uint16_t    regulator_pcmc_de_enter_pct  = PCMC_DE_ENTER_PCT;
volatile uint16_t    regulator_pcmc_de_exit_pct   = PCMC_DE_EXIT_PCT;
volatile uint16_t    regulator_pcmc_de_ifl_ma     = 0u;
volatile float       regulator_pcmc_de_floor_ma   = 0.0f;
volatile uint8_t     regulator_pcmc_de_dcm        = 0u;
volatile uint16_t    regulator_pcmc_de_q2_off_ns  = 0u;
volatile uint32_t    regulator_pcmc_de_floor_exits = 0u;
static uint16_t      pcmc_de_floor_cycles = 0u;
static uint32_t      pcmc_de_dcm_ton_ns   = 0u;   /* the duty law's last DCM on-time (mode 3's tracker seed) */
/* Mode 3, Q4's refresh in the DCM tail (pcmc_de_tail_refresh_ns): 1 = after L1's
 * current is back at 0 and IL_MON's hold-off before the next pulse, whenever
 * that fits; 0 = at the period start (that period's pulse blind, on the
 * tracked on-time).  Telemetry: the refresh's start in the period, 0 = at
 * the period start. */
volatile uint8_t     regulator_pcmc_de_tail_enable = PCMC_DE_TAIL_ENABLE_DEFAULT;
volatile uint16_t    regulator_pcmc_de_holdoff_ns  = PCMC_DE_HOLDOFF_NS;
volatile uint16_t    regulator_pcmc_de_tail_ns     = 0u;
/* Mode 3 under the floor's load I_fl: 1 = the pulses stop for whole PID
 * cycles while V_out is over v_cmd + regulator_pcmc_de_skip_mv (until it is
 * back under a third of that), and mode 3 stays (no LIGHT_LOAD exit to the
 * duty law); 0 = the LIGHT_LOAD exits.  Telemetry: skipping this cycle, and
 * PID cycles skipped. */
volatile uint8_t     regulator_pcmc_de_skip_enable = PCMC_DE_SKIP_ENABLE_DEFAULT;
volatile uint16_t    regulator_pcmc_de_skip_mv     = PCMC_DE_SKIP_MV;
volatile uint8_t     regulator_pcmc_de_skip_active = 0u;
volatile uint32_t    regulator_pcmc_de_skip_cycles = 0u;
/* Mode 3 over-voltage skip: 1 = the pulses also stop for whole PID cycles while V_out is over v_cmd + the
 * skip band (skip_above_mv, mode 0's watchdog band), whatever the command, until it is back under half the
 * band.  Mode 0's ADC watchdog skip is off in mode 3 (regulator_ccm_active), so without it a load drop
 * leaves only the PI: bench 2026-12-07, output switch opened at 12 V, the command fell 15 % in 1.3 ms and
 * V_out reached SW_OVP. */
volatile uint8_t     regulator_pcmc_de_ov_skip_enable = PCMC_DE_OV_SKIP_ENABLE_DEFAULT;
/* Mode 3: 1 = the backstop is at least the 1/4 tracker's (peak_mode_de_cycle), 0 = the last capture's alone. */
volatile uint8_t     regulator_pcmc_de_bs_track = 0u;   /* 1: no measured effect on the dips (2026-12-07) */
volatile uint16_t    regulator_pcmc_de_ov_skip_permille = PCMC_DE_OV_SKIP_PERMILLE;
volatile uint32_t    regulator_pcmc_de_ov_skip_cycles = 0u;
/* Mode 3's entry seed, command / measured current per 1 V of V_out (settled
 * mode 3 learns it).  COMP1 trips 0.1-0.35 A over the threshold, more at high
 * V_out, so the command settles under the measured current: 0.95 at 9 V, 0.80
 * at 15 V, 0.66 at 20 V (bench 2026-11-30); the table starts on that line.
 * Seeding at the measured current overshot past the band and chattered on
 * EPR 28 -> 20 V (stress, same day). */
#define PCMC_DE_K_BINS 32u
volatile float regulator_pcmc_de_k[PCMC_DE_K_BINS];
static bool pcmc_de_k_init = false;
static float pcmc_de_k_at(uint32_t v_out_mv)
{
    if (!pcmc_de_k_init)
    {
        for (uint32_t i = 0u; i < PCMC_DE_K_BINS; i++)
        {
            float k = 1.2f - 0.027f * ((float)i + 0.5f);
            regulator_pcmc_de_k[i] = (k < 0.5f) ? 0.5f : ((k > 1.0f) ? 1.0f : k);
        }
        pcmc_de_k_init = true;
    }
    uint32_t i = v_out_mv / 1000u;
    if (i >= PCMC_DE_K_BINS) { i = PCMC_DE_K_BINS - 1u; }
    return regulator_pcmc_de_k[i];
}

/** Mode 3 (PCMC_CCM_DE): the peak floor, m1 x regulator_pcmc_de_min_on_ns [A]. */
static float pcmc_de_floor_pk_a(uint32_t v_in_mv, uint32_t v_out_mv)
{
    const float m1 = (v_in_mv > v_out_mv) ? (float)(v_in_mv - v_out_mv) * 1e-3f / ((float)INDUCTOR_VALUE_NH * 1e-9f)
                                          : 0.0f;
    return m1 * (float)regulator_pcmc_de_min_on_ns * 1e-9f;
}

/** I_fl: the average current of a floor-peak triangle in every period [mA]
 *  (DCM: I_pk (t_on + t_dis) / 2T; a triangle longer than T is clamped to T). */
static float pcmc_de_ifl_ma(uint32_t v_in_mv, uint32_t v_out_mv, uint32_t period_ns)
{
    if (v_out_mv < 500u || period_ns == 0u) { return 0.0f; }
    const float i_pk = pcmc_de_floor_pk_a(v_in_mv, v_out_mv);
    const float t_dis_ns = i_pk * (float)INDUCTOR_VALUE_NH / ((float)v_out_mv * 1e-3f);
    float t_ns = (float)regulator_pcmc_de_min_on_ns + t_dis_ns;
    if (t_ns > (float)period_ns) { t_ns = (float)period_ns; }
    return 1e3f * i_pk * t_ns / (2.0f * (float)period_ns);
}

/** The voltage loop's command that puts COMP1's threshold at the floor
 *  (inverse of pcmc_ccm_command's i_thr = i_cmd + m1 t_ff / 2 - m1 tau) [mA]. */
static float pcmc_de_floor_cmd_ma(uint32_t v_in_mv, uint32_t v_out_mv, uint32_t t_ff_ns)
{
    const float m1_a_ns = (v_in_mv > v_out_mv) ? (float)(v_in_mv - v_out_mv) * 1e-3f / (float)INDUCTOR_VALUE_NH : 0.0f;
    float f = 1e3f * (pcmc_de_floor_pk_a(v_in_mv, v_out_mv) - 0.5f * m1_a_ns * (float)t_ff_ns +
                      m1_a_ns * (float)regulator_pcmc_ccm_delay_ns);
    if (f < -(float)PCMC_CCM_I_MIN_MA) { f = -(float)PCMC_CCM_I_MIN_MA; }
    return f;
}
/** Mode 3: the voltage loop's average-current command -> pcmc_ccm_command's
 *  CCM-form command (whose peak is i_cmd + R, R = m1 t_ff / 2 the half ripple).
 *  CCM (i_avg >= R): unchanged.  DCM: a triangle of peak I_pk every period
 *  averages I_pk^2 / (4 R) (t_ff = T V_out / V_in), so I_pk = 2 sqrt(i_avg R);
 *  the two meet at i_avg = R.  Keeps the loop's plant ~1 A/A in both modes
 *  (the CCM form alone left 280 mA at a command of -1.1 A, gain ~0.3, and
 *  V_out ran into SW_OVP: bench 2026-11-30 pd_de2).  r_ma is R, from
 *  pcmc_de_half_ripple_ma (it moves with V_in and V_out only). [mA] */
static float pcmc_de_half_ripple_ma(uint32_t v_in_mv, uint32_t v_out_mv, uint32_t t_ff_ns)
{
    const float m1_a_ns = (v_in_mv > v_out_mv) ? (float)(v_in_mv - v_out_mv) * 1e-3f / (float)INDUCTOR_VALUE_NH : 0.0f;
    return 1e3f * 0.5f * m1_a_ns * (float)t_ff_ns;
}
static inline float pcmc_de_avg_to_cmd_ma(float i_avg_ma, float r_ma)
{
    if (i_avg_ma >= r_ma) { return i_avg_ma; }
    const float i = (i_avg_ma > 0.0f) ? i_avg_ma : 0.0f;
    return 2.0f * sqrtf(i * r_ma) - r_ma;
}
/** Slope compensation at least this many permille of m2 (pcmc_ccm_command's ma_min_frac). */
volatile uint16_t    regulator_pcmc_ccm_slope_pm   = PCMC_CCM_SLOPE_PM;
/** 1: the ramp is at the threshold at the tracked on-time; 0: at T V_out / V_in (as the ripple term). */
volatile uint8_t     regulator_pcmc_ccm_ramp_track = 1u;
/* COMP1's 0 A level in DAC3 codes, measured at each start (il_zero_measure);
 * IL_MON_ZERO_DAC_COUNTS until then, or if the search failed (telemetry: the
 * last result, 0 = failed). */
volatile uint16_t    regulator_il_zero_dac         = IL_MON_ZERO_DAC_COUNTS;
volatile uint16_t    regulator_il_zero_meas        = 0u;
volatile uint8_t     regulator_pcmc_ccm_active     = 0u;
volatile uint16_t    regulator_pcmc_ccm_ton_ns     = 0u;
volatile uint16_t    regulator_pcmc_ccm_meas_ns    = 0u;
volatile float       regulator_pcmc_ccm_ithr_ma    = 0.0f;
volatile uint16_t    regulator_pcmc_ccm_step       = 0u;
volatile uint32_t    regulator_pcmc_ccm_samples    = 0u;
volatile uint32_t    regulator_pcmc_ccm_bs_hits    = 0u;
static uint32_t      pcmc_ccm_track_ticks = 0u;   /* tracked on-time */
static uint32_t      pcmc_ccm_a4_ticks    = 0u;   /* Q1 on, as last written */
static uint32_t      pcmc_ccm_bs_ticks    = 0u;   /* CMP2 backstop, as last written */
static bool          pcmc_ccm_was         = false;
/* Timer B CPT1 (Q1's turn-off) by DMA, the last two periods (pcmc_ccm_capture_dma_init) */
#define PCMC_CPT_DMA_CH    DMA2_Channel1
#define PCMC_CPT_DMAMUX_CH DMAMUX1_Channel8
static volatile uint32_t pcmc_ccm_cpt_ring[2] = {0u, 0u};
/* Timer A's EEV4 (COMP1) filter: 0001 = blanking from Timer A's reset to its
 * CMP1 (MX_HRTIM1_Init, every mode); 0101 = TIMFLTR1, blanking from Timer B's
 * reset to Timer B CMP1 (RM0440 Table 242), in buck CCM peak current mode:
 * Timer B's period is the refresh pair and its CMP1 the refresh pulse's end
 * (TIMEVNT1), so COMP1 is masked for that whole pulse.  IL_MON is held by the
 * AD8410A's deglitch after the refresh's SW2 steps and then jumps to the true
 * current: unmasked, COMP1 cut the refresh pulse there (bench 2026-11-22). */
#define EEV4_FLTR_TA_CMP1   1u
#define EEV4_FLTR_TB_CMP1   5u
static inline void timer_a_eev4_filter(uint32_t code)
{
    HRTIM_Timerx_TypeDef *ta = &HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_A];
    const uint32_t v = (ta->EEFxR1 & ~HRTIM_EEFR1_EE4FLTR_Msk) | (code << HRTIM_EEFR1_EE4FLTR_Pos);
    if (v != ta->EEFxR1) { ta->EEFxR1 = v; }
}


/* =========================================================================
 * PID controller instance
 * =========================================================================*/

static PidState  pid_state;
static PidConfig pid_config;

/* =========================================================================
 * Soft-start state
 * =========================================================================*/

/** Soft-start incremental setpoint (ramps from 0 to target_voltage_mv). */
static volatile uint32_t softstart_setpoint_mv = 0u;

/** True while the soft-start ramp is in progress. */
static volatile bool softstart_active = false;

/** PID ticks left in which the relative UVP stays off after the ramp ends,
 *  until V_out first reaches SOFT_START_SETTLE_PCT of the setpoint
 *  (SOFT_START_SETTLE_MS).  0 = UVP armed. */
static volatile uint16_t uvp_settle_ticks = 0u;
/** Telemetry: PID ticks the last start needed after its ramp to reach
 *  SOFT_START_SETTLE_PCT (0xFFFF: it never did, UVP armed at the deadline). */
volatile uint16_t regulator_start_settle_ticks = 0u;
/** Telemetry: starts that needed the settle window (reached past the ramp). */
volatile uint32_t regulator_start_settle_late = 0u;

/* OUTPUT_EN is asserted by the PID ISR (step 4c) once V_out is regulating,
 * not by power_path_enable(); see OUTPUT_CONNECT_MARGIN_MV.              */
static volatile bool output_switch_on = false;

_Static_assert(AWD_FILTER_SAMPLES >= 1u && AWD_FILTER_SAMPLES <= 8u, "AWD_FILTER_SAMPLES 1..8");
_Static_assert(DCM_PULSE_START_TICKS + HRTIM_NS_TO_TICKS(DCM_ON_TIME_CEIL_NS) +
               DCM_REFRESH_DEADTIME_TICKS < HRTIM_PERIOD_COUNTS,
               "DCM_ON_TIME_CEIL_NS does not fit in the period");

/** The target the loop regulates to: target_voltage_mv followed at
 *  SETPOINT_SLEW_UP_MV_PER_CYCLE / SETPOINT_SLEW_DOWN_MV_PER_CYCLE (PID ISR
 *  step 4a).  Telemetry for bu.                                           */
volatile uint32_t regulator_commanded_mv = 0u;

/** What the relative OVP is measured against (PID ISR step 4a): the
 *  commanded setpoint, except during a downward transition, when it holds
 *  the level the transition started from until the setpoint is there and
 *  V_out is within OVP_HOLD_RELEASE_PCT of it.  Telemetry for bu.         */
volatile uint32_t regulator_ovp_ref_mv = 0u;

/** V_in low-passed for mode selection (VIN_FILTER_SHIFT).                */
volatile uint32_t regulator_vin_filt_mv = 0u;
volatile uint32_t regulator_bb_up_pm   = BB_UP_PERMILLE;    /* buck edge, permille of V_in */
volatile uint32_t regulator_bb_down_pm = BB_DOWN_PERMILLE;

/** Peak-current comparator thresholds, DAC counts: protection only
 *  (PEAK_PROTECT_PCT above the mode's commanded peak limit; step 6).       */
#define PEAK_PROTECT_MA(peak_ma) (((peak_ma) * PEAK_PROTECT_PCT / 100u) < PEAK_PROTECT_MAX_MA \
                                      ? ((peak_ma) * PEAK_PROTECT_PCT / 100u) : PEAK_PROTECT_MAX_MA)
#define PEAK_PROTECT_COUNTS       IL_MA_TO_DAC_COUNTS(PEAK_PROTECT_MA(DCM_MAX_PEAK_MA))
#define PEAK_PROTECT_COUNTS_BB    IL_MA_TO_DAC_COUNTS(PEAK_PROTECT_MA(DCM_MAX_PEAK_MA_BB))
#define PEAK_PROTECT_COUNTS_BOOST IL_MA_TO_DAC_COUNTS(PEAK_PROTECT_MA(DCM_MAX_PEAK_MA_BOOST))
_Static_assert(PEAK_PROTECT_COUNTS <= PID_OUTPUT_MAX, "PEAK_PROTECT_COUNTS over the DAC range");

/* =========================================================================
 * Predictive synchronous rectification (regulator_config.h, SR_*)
 *
 * The rectifier edges come from Timer C (Q2, TA2: events 3 = C CMP2 on,
 * 4 = C CMP3 off) and Timer D (Q3, TB1: events 5 = D CMP3 on, 6 = D CMP4
 * off).  C and D only count: their outputs are never enabled.  All four
 * timers run in lockstep (started in one MCR write, same period and
 * prescaler) with preload, updating at their period roll-over (TRSTU); the
 * PID ISR holds the updates (CR1 TxUDIS) while it writes a cycle's compares,
 * so every period uses one consistent set of edges.  A write landing between
 * an old pulse end and a new rectifier start can then never overlap a pulse
 * switch and its rectifier (shoot-through).  "Parked" compares
 * (HRTIM_CMP_PARKED) never match: no rectifier that period.
 * =========================================================================*/
volatile uint8_t  regulator_sr_enable = SR_ENABLE_DEFAULT;   /**< runtime switch */
/** Buck DCM with Q3 held on (2026-12-17, bench, default 0): SW2 sits at V_out so
 *  the AD8410A (common mode SW2) sees no step.  Timer B runs two switching periods;
 *  Q2 and Q4 refresh together at its start (L1 sees 0 V), Q3 is on the rest.  The
 *  pulse of the refresh period follows an SW2 step; the other one does not. */
volatile uint8_t  regulator_buck_q3_hold = 0u;
static bool       buck_q3_hold_on = false;
volatile uint16_t regulator_sr_on_ns  = 0u;   /**< last window programmed, ns from */
volatile uint16_t regulator_sr_off_ns = 0u;   /**< the period start; 0 = none       */
/** Rectifier fade-in, 0 to SR_BLEND_FULL: switching it on at once steps the
 *  plant gain (the 2-3 V diode drop leaves the freewheel path; at 5 V that
 *  is about +50 % charge per pulse) and overshot to the relative OVP on
 *  2026-10-15.  The window and the model's diode term follow the blend over
 *  SR_BLEND_FULL PID cycles; switching off is immediate. */
#define SR_BLEND_FULL 2000u   /* 100 ms at 20 kHz */
volatile uint16_t regulator_sr_blend = 0u;
/** Buck phase 2 (Q3 window, Q4 refresh) enabled: follows regulator_sr_enable
 *  from the PID ISR, so the switch works without a restart. */
static bool buck_phase2_on = false;
_Static_assert(HRTIM_PERIOD_COUNTS < HRTIM_CMP_PARKED, "parked compare must be beyond the period");

#define HRTIM_TIMER_ABCD_UDIS (HRTIM_CR1_TAUDIS | HRTIM_CR1_TBUDIS | HRTIM_CR1_TCUDIS | HRTIM_CR1_TDUDIS)
/* Timer E (DAC3 sawtooth triggers) updates with A-D. */
#define HRTIM_TIMER_ABCD_SWU  (HRTIM_CR2_TASWU | HRTIM_CR2_TBSWU | HRTIM_CR2_TCSWU | HRTIM_CR2_TDSWU | \
                               HRTIM_CR2_TESWU)

/** Transfer every preloaded register of Timers A-D now (configuration
 *  writes outside the PID ISR: init, mode changes, bench PWM). */
static inline void hrtim_update_now(void)
{
    HRTIM1->sCommonRegs.CR2 |= HRTIM_TIMER_ABCD_SWU;
}

/** No rectifier edges (preloaded: from the next update). */
static void hrtim_park_sr(void)
{
    HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_C].CMP2xR = HRTIM_CMP_PARKED;
    HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_C].CMP3xR = HRTIM_CMP_PARKED;
    HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_D].CMP3xR = HRTIM_CMP_PARKED;
    HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_D].CMP4xR = HRTIM_CMP_PARKED;
    regulator_sr_on_ns  = 0u;
    regulator_sr_off_ns = 0u;
}
/* =========================================================================
 * Switching period and buck forced CCM (regulator_config.h section 6b,
 * Core/Src/buck_ccm.c, plans/ccm-buck-50w.md)
 *
 * Timers A-D run at sw_period_ticks: HRTIM_PERIOD_COUNTS in boost and
 * buck-boost, and in buck BUCK_PERIOD_COUNTS_400 when regulator_ccm_enable
 * and regulator_buck_fsw_khz == 400 at entry.  The master (ADC1 trigger)
 * stays at HRTIM_PERIOD_COUNTS.  hrtim_set_switching_period() changes it
 * with the outputs off and resets every counter together.
 *
 * In CCM the PID ISR stops the DCM modulator and pulse skipping, holds the
 * DCM loop's integrator, and computes Q1's on-time from buck_ccm_limit()
 * and buck_ccm_update();
 * the timing comes from buck_ccm_timing().  Timer B's period becomes
 * CCM_REFRESH_INTERVAL_NS so Q4 refreshes Q3's bootstrap once per interval
 * (buck_ccm.h).  Entering and leaving only rewrites preloaded registers:
 * Timers A, C, D take them at their next roll-over and Timer B at its own,
 * which is always also a Timer A roll-over.
 * =========================================================================*/
static uint32_t sw_period_ticks = HRTIM_PERIOD_COUNTS;
static uint32_t sw_period_ns    = (uint32_t)(1000000000ull / HRTIM_SWITCHING_FREQ_HZ);
/* VPERIOD_PRODUCT_FITS: the ISR's period x voltage products (sw_period_ns or a CCM on-time, at most a
 * 16-bit HRTIM period = 12047 ns, times V_in or V_out, at most their ADC full scales) fit 32 bits, so
 * they divide with UDIV instead of the 64-bit library divide (2026-12-12, ~0.4 us of the PID ISR). */
_Static_assert((uint64_t)((0xFFFFu * 1000u) / BUCK_CCM_TICKS_PER_US + 1u) *
               (VD_MON_FULL_SCALE_MV > VS_MON_FULL_SCALE_MV ? VD_MON_FULL_SCALE_MV : VS_MON_FULL_SCALE_MV)
               < 0xFFFFFFFFull, "VPERIOD_PRODUCT_FITS");

volatile uint8_t  regulator_ccm_enable      = CCM_ENABLE_DEFAULT;
volatile uint16_t regulator_buck_fsw_khz    = BUCK_FSW_KHZ_DEFAULT;
volatile uint16_t regulator_ccm_deadtime_ns = CCM_DEADTIME_NS_DEFAULT;
volatile float    regulator_ccm_ki          = CCM_KI_DEFAULT;
volatile uint16_t regulator_ccm_ocp_ma      = CCM_OCP_MA_DEFAULT;
volatile uint16_t regulator_ccm_refresh_ns  = CCM_REFRESH_NS;
volatile uint16_t regulator_ccm_refresh_interval_ns = CCM_REFRESH_INTERVAL_NS;
volatile uint16_t regulator_fsw_khz         = (uint16_t)(HRTIM_SWITCHING_FREQ_HZ / 1000u);
volatile uint8_t  regulator_ccm_active      = 0u;
volatile float    regulator_ccm_u_mv        = 0.0f;
volatile uint32_t regulator_ccm_entries     = 0u;
volatile uint32_t regulator_ccm_exits       = 0u;
volatile uint8_t  regulator_ccm_exit_reason = REGULATOR_CCM_EXIT_NONE;
volatile int32_t  regulator_i_out_filt_ma   = 0;
volatile int32_t  regulator_i_in_filt_ma    = 0;
volatile int32_t  regulator_p_in_mw         = 0;
volatile int32_t  regulator_p_out_mw        = 0;
volatile int32_t  regulator_il_avg_ma       = 0;
volatile int16_t  regulator_il_gain_permille = 1000;
volatile int16_t  regulator_il_offset_ma    = 0;
volatile int16_t  regulator_id_gain_permille = ID_GAIN_PERMILLE_DEFAULT;
volatile int16_t  regulator_id_offset_ma    = ID_OFFSET_MA_DEFAULT;
volatile int16_t  regulator_is_gain_permille = IS_GAIN_PERMILLE_DEFAULT;
volatile int16_t  regulator_is_offset_ma    = IS_OFFSET_MA_DEFAULT;
volatile uint8_t  regulator_ccm_handover    = CCM_HANDOVER_DEFAULT;
volatile int16_t  regulator_ccm_entry_dt_ns = 0;
volatile int16_t  regulator_ccm_entry_iv_ma = 0;
volatile int16_t  regulator_ccm_exit_dt_ns  = 0;
volatile int16_t  regulator_ccm_exit_iv_ma  = 0;
volatile int16_t  regulator_ccm_exit_i0_ma  = 0;
volatile uint32_t regulator_ccm_handover_timeouts = 0u;
volatile int32_t  regulator_il_ma           = 0;
volatile uint16_t regulator_ccm_ilim_ma     = CCM_ILIM_MA_DEFAULT;
volatile uint16_t regulator_ccm_ilim_ramp_ma_s = 0u;   /* 0 off; cleared at every stop and fault */
volatile uint16_t regulator_ccm_ilim_target_ma = 0u;
static int32_t    ilim_ramp_q = -1;   /* regulator_ccm_ilim_ma x PID_EXECUTION_RATE_HZ; -1 not started */
volatile int32_t  regulator_ccm_ocp_fs_ma   = 0;   /* SW_OCP's full-scale level (5c), telemetry */
volatile float    regulator_ccm_ilim_kl     = CCM_ILIM_KL_DEFAULT;
volatile float    regulator_ccm_ilim_kl_ccm = CCM_ILIM_KL_CCM_DEFAULT;
volatile uint16_t regulator_ccm_ilim_slew_ma_ms = CCM_ILIM_SLEW_MA_MS_DEFAULT;
volatile uint16_t regulator_ccm_ilim_eff_ma = 0u;
volatile uint8_t  regulator_ccm_entry_blind = CCM_ENTRY_BLIND_DEFAULT;
volatile uint32_t regulator_ccm_blind_early = 0u;
static uint16_t   ccm_blind_left = 0u;   /* PID cycles left in the entry's open-loop window */
static int32_t    ccm_blind_i0_ma = 0;   /* the current the limit read at the entry */
volatile uint8_t  regulator_ccm_kind_switch = CCM_KIND_SWITCH_DEFAULT;
volatile uint8_t  regulator_ccm_down        = CCM_DOWN_DEFAULT;
static uint8_t    ccm_floor_cycles = 0u;   /* PID cycles at the kind's shortest pulse, V_out over the reference */
volatile uint32_t regulator_ccm_kind_switches = 0u;
volatile uint8_t  regulator_ccm_kind_switch_last = 0u;
volatile uint8_t  regulator_ccm_ilim_src    = CCM_ILIM_SRC_DEFAULT;
volatile uint8_t  regulator_ccm_ilim_fast   = CCM_ILIM_FAST_DEFAULT;
volatile uint8_t  regulator_ccm_entry_ramp  = CCM_ENTRY_RAMP_DEFAULT;
volatile uint16_t regulator_ccm_peak_ma     = CCM_PEAK_MA_DEFAULT;
volatile uint8_t  regulator_ccm_limiting    = 0u;
volatile uint16_t regulator_cl_uvp_mv       = 0u;
volatile float    regulator_ccm_v_lim_mv    = 0.0f;
volatile int32_t  regulator_ccm_i_lim_meas_ma = 0;
volatile int32_t  regulator_ccm_i_avg_ma    = 0;
volatile uint32_t regulator_ccm_limit_entries = 0u;
static RegulatorCcmExit ccm_exit_request = REGULATOR_CCM_EXIT_NONE;
volatile uint32_t regulator_ccm_exit_log[8][2];
volatile uint32_t regulator_ccm_exit_log_index = 0u;
static uint8_t ccm_mode_settle = 0u;

static BuckCcmState ccm_state;
/* CCM handover (buck_ccm.h): the entry's steady edges, written one period
 * after its first; whether this cycle's exit takes the last-period step. */
static BuckCcmTiming ccm_entry_steady;
static bool ccm_entry_pending = false;
static bool ccm_exit_handover = false;
/* DCM's I_cmd minus the measured current at the last entry, and the
 * setpoint then (CCM_EXIT_DCM_ADD_*); negative: none. */
static int32_t  ccm_dcm_add_ma = -1;
static uint32_t ccm_dcm_add_sp_mv = 0u;
/* The current limit (step 5d): only its limit fields are used, in CCM and
 * DCM alike; CCM's law takes v_cmd and limiting from it each cycle. */
static BuckCcmState ilim_state;
static uint16_t ccm_dwell     = 0u;   /* PID cycles since entry (saturating)  */
static uint16_t ccm_hold      = 0u;   /* PID cycles before re-entry is allowed */
static uint16_t ccm_ocp_count = 0u;
static uint16_t ccm_over_count = 0u;
static uint16_t ccm_switch_cycles = 0u;   /* PID cycles with the output switch closed */
static uint16_t ccm_clamp_cycles  = 0u;   /* PID cycles in a row at the longest pulse */
/* The integrator CCM last ran with, per setpoint band (CCM_U0_BAND_MV),
 * kept across starts: at light load it carries the dead-time and refresh
 * offsets the feedforward misses (bench 2026-10-21/23: -0.18 V at 5 V to
 * -0.42 V at 20 V, 400 kHz, 25.3 ohm). */
typedef struct { float u_v, v_ref_v; uint32_t period_ns; uint8_t kind; } CcmULearned;
static CcmULearned ccm_u_learned[4];
_Static_assert(sizeof ccm_u_learned / sizeof ccm_u_learned[0] == CCM_U0_BANDS, "one entry per band");
static uint32_t ccm_vin0_mv   = 0u;   /* V_in at entry (CCM_VIN_RISE_MV)       */
/* Which CCM runs (buck_ccm.h): buck in REGULATOR_MODE_BUCK; boost in
 * REGULATOR_MODE_BOOST, and in REGULATOR_MODE_BUCK_BOOST once V_ref is
 * CCM_BOOST_ENTER_PERMILLE over the lowest V_out boost CCM reaches
 * (boost_ccm_v_min); it leaves under CCM_BOOST_EXIT_PERMILLE of it.  The
 * band below that (about 0.9-1.03 V_in) runs band CCM (buck_ccm.h, band):
 * the boost legs with Q1's off window widened to CCM_BAND_Q2_NS. */
#define CCM_KIND_NONE  0u
#define CCM_KIND_BUCK  1u
#define CCM_KIND_BOOST 2u
#define CCM_KIND_BAND  3u
volatile uint8_t regulator_ccm_kind  = CCM_KIND_NONE;   /* telemetry: the running kind   */
volatile uint8_t regulator_ccm_boost = CCM_BOOST_ENABLE_DEFAULT;   /* 0: boost CCM off */
volatile uint8_t regulator_ccm_band  = CCM_BAND_ENABLE_DEFAULT;    /* 0: band CCM off  */
volatile uint16_t regulator_ccm_band_q2_ns = CCM_BAND_Q2_NS;       /* Q2's window in band CCM */

/** CCM_U0_BAND_MV band of a setpoint. */
static uint32_t ccm_u_band(uint32_t setpoint_mv)
{
    static const uint16_t edges_mv[CCM_U0_BANDS - 1u] = CCM_U0_BAND_MV;
    uint32_t b = 0u;
    while (b < CCM_U0_BANDS - 1u && setpoint_mv >= edges_mv[b]) { b++; }
    return b;
}

CCM_FUNC static void ccm_timing_cfg(BuckCcmTimingCfg *c, uint8_t kind)
{
    uint32_t dt = regulator_ccm_deadtime_ns;
    if (dt < CCM_DEADTIME_NS_MIN) { dt = CCM_DEADTIME_NS_MIN; }
    if (dt > CCM_DEADTIME_NS_MAX) { dt = CCM_DEADTIME_NS_MAX; }
    uint32_t rf = regulator_ccm_refresh_ns;
    if (rf < CCM_REFRESH_NS_MIN) { rf = CCM_REFRESH_NS_MIN; }
    if (rf > CCM_REFRESH_NS_MAX) { rf = CCM_REFRESH_NS_MAX; }
    uint32_t start = rf + 2u * dt + CCM_PULSE_GUARD_NS;
    if (start < BOOTSTRAP_REFRESH_NS + DCM_REFRESH_DEADTIME_NS) { start = BOOTSTRAP_REFRESH_NS + DCM_REFRESH_DEADTIME_NS; }
    const uint32_t ivl = regulator_ccm_refresh_interval_ns;
    c->period_ns           = sw_period_ns;
    c->pulse_start_ns      = start;
    c->dt_ns               = dt;
    c->refresh_ns          = rf;
    c->refresh_interval_ns = (ivl == 0u) ? sw_period_ns : ivl;   /* invalid multiples: cfg_valid */
    /* Peak current mode needs periods with no refresh in them (step 6c) */
    if (regulator_pcmc_ccm && c->refresh_interval_ns < 2u * sw_period_ns) { c->refresh_interval_ns = 2u * sw_period_ns; }
    c->min_on_ns           = CCM_MIN_ON_NS;
    c->min_q2_end_ns       = CCM_MIN_Q2_END_NS;
    if (kind == CCM_KIND_BOOST)
    {
        /* Q2 refreshes Q1 inside every Q4 pulse (buck_ccm.h, boost) */
        c->pulse_start_ns      = rf + 2u * dt + CCM_PULSE_GUARD_NS;
        c->refresh_interval_ns = sw_period_ns;
    }
    else if (kind == CCM_KIND_BAND)
    {
        /* Q2's window is the buck off-time; Q4 may end inside it */
        uint32_t q2 = regulator_ccm_band_q2_ns;
        if (q2 < CCM_BAND_Q2_NS_MIN) { q2 = CCM_BAND_Q2_NS_MIN; }
        if (q2 > CCM_BAND_Q2_NS_MAX) { q2 = CCM_BAND_Q2_NS_MAX; }
        c->refresh_ns          = q2;
        c->pulse_start_ns      = CCM_BAND_MIN_ON_NS;
        c->refresh_interval_ns = sw_period_ns;
    }
}

/* ccm_cfg_valid is a pure function of the timing config, whose inputs are bench variables that change
 * rarely, but 5b's entry test asks every DCM tick: the last answer per kind is stored with the config it
 * was for (2026-12-12, PID ISR time).  Same result, recomputed only when a field differs. */
_Static_assert(sizeof(BuckCcmTimingCfg) == 7u * 4u, "ccm_cfg_valid memo compares whole words");
static bool ccm_cfg_valid(const BuckCcmTimingCfg *c, uint8_t kind)
{
    static BuckCcmTimingCfg memo_cfg[4];
    static uint8_t memo_ok[4];   /* bit 0 valid, bit 1 memo filled */
    const uint32_t k = kind & 3u;
    if ((memo_ok[k] & 2u) != 0u)
    {
        const uint32_t *a = (const uint32_t *)&memo_cfg[k], *b = (const uint32_t *)c;
        uint32_t diff = 0u;
        for (uint32_t i = 0u; i < sizeof *c / 4u; i++) { diff |= a[i] ^ b[i]; }
        if (diff == 0u) { return (memo_ok[k] & 1u) != 0u; }
    }
    bool ok;
    if (kind == CCM_KIND_BAND)  { ok = band_ccm_cfg_valid(c); }
    else { ok = (kind == CCM_KIND_BOOST) ? boost_ccm_cfg_valid(c) : buck_ccm_cfg_valid(c); }
    memo_cfg[k] = *c;
    memo_ok[k]  = (uint8_t)(2u | (ok ? 1u : 0u));
    return ok;
}

/** The CCM kind for a mode and setpoint (above), with hysteresis on the
 *  boost entry when `active` is already CCM_KIND_BOOST. */
static uint8_t ccm_kind_for(RegulatorMode mode, uint32_t setpoint_mv, uint32_t v_in_mv, uint8_t active)
{
    if (mode == REGULATOR_MODE_BUCK) { return CCM_KIND_BUCK; }
    if (!regulator_ccm_boost)       { return CCM_KIND_NONE; }
    BuckCcmTimingCfg c;
    ccm_timing_cfg(&c, CCM_KIND_BOOST);
    const float v_min_mv = boost_ccm_v_min(&c, (float)v_in_mv);
    const float v_max_mv = boost_ccm_v_max(&c, (float)v_in_mv);
    const uint32_t pm = (active == CCM_KIND_BOOST) ? CCM_BOOST_EXIT_PERMILLE : CCM_BOOST_ENTER_PERMILLE;
    if ((float)setpoint_mv * 100.0f > v_max_mv * (float)CCM_DUTY_ENTER_PCT) { return CCM_KIND_NONE; }
    if ((float)setpoint_mv * 1000.0f >= v_min_mv * (float)pm)                { return CCM_KIND_BOOST; }
    /* Under boost's floor: band CCM in buck-boost, down to CCM_BAND_ENTER_PERMILLE
     * over its own floor (CCM_BAND_EXIT_PERMILLE once running). */
    if (!regulator_ccm_band || mode != REGULATOR_MODE_BUCK_BOOST)            { return CCM_KIND_NONE; }
    ccm_timing_cfg(&c, CCM_KIND_BAND);
    const uint32_t pb = (active == CCM_KIND_BAND) ? CCM_BAND_EXIT_PERMILLE : CCM_BAND_ENTER_PERMILLE;
    if ((float)setpoint_mv * 1000.0f < boost_ccm_v_min(&c, (float)v_in_mv) * (float)pb) { return CCM_KIND_NONE; }
    return CCM_KIND_BAND;
}

/** Synchronized ADC trigger (adc_monitor.h), DCM and any mode outside CCM:
 *  the scan ends ADC_SYNC_DCM_END_NS before the period does, after the
 *  pulse and the discharge (as ADC_VD_SAMPLE_END_NS placed VD_MON's window
 *  before), and clear of the next period's refresh. */
static uint32_t adc_sync_dcm_trigger_ticks(uint32_t per_ticks)
{
    const uint32_t lead = HRTIM_NS_TO_TICKS_RT(ADC_SYNC_LATENCY_NS + ADC_SYNC_SCAN_NS + ADC_SYNC_DCM_END_NS);
    return (per_ticks > lead + BUCK_CCM_MIN_COMPARE) ? (per_ticks - lead) : BUCK_CCM_MIN_COMPARE;
}

/** Synchronized ADC trigger in two candidate quiet intervals [as, ae) and
 *  [bs, be) of the period (ticks; an empty interval has e <= s): the kept
 *  V sample's window is centered in the one with more room, then moved so
 *  the current sample (the scan's last) also ends ADC_SYNC_EDGE_GUARD_NS
 *  before the interval does and the V window starts that long after it.
 *  A trigger before the period start wraps into the previous period (the
 *  scan is periodic; the discarded first V sample may sit in noise). */
CCM_FUNC static uint32_t adc_sync_place(uint32_t per, uint32_t as, uint32_t ae, uint32_t bs, uint32_t be)
{
    const uint32_t off_v = HRTIM_NS_TO_TICKS_RT(ADC_SYNC_LATENCY_NS + ADC_SYNC_V_START_NS);
    const uint32_t off_e = HRTIM_NS_TO_TICKS_RT(ADC_SYNC_LATENCY_NS + ADC_SYNC_SCAN_NS);
    const uint32_t vwin  = HRTIM_NS_TO_TICKS_RT(ADC_SYNC_V_SAMPLE_NS);
    const uint32_t span  = off_e - off_v;          /* kept V start to the current sample's end */
    const uint32_t guard = HRTIM_NS_TO_TICKS_RT(ADC_SYNC_EDGE_GUARD_NS);
    const uint32_t la = (ae > as) ? (ae - as) : 0u, lb = (be > bs) ? (be - bs) : 0u;
    const bool use_a = la >= lb;
    const uint32_t s = use_a ? as : bs, len = use_a ? la : lb;
    uint32_t v0;                                   /* kept V window start */
    if (len >= span + 2u * guard)
    {
        v0 = s + len / 2u - vwin / 2u;             /* V centered ...                       */
        if (v0 < s + guard) { v0 = s + guard; }
        if (v0 + span > s + len - guard) { v0 = s + len - guard - span; }   /* ... unless I would cross the edge */
    }
    else if (len >= vwin + 2u * guard)
    {
        v0 = s + (len - vwin) / 2u;                /* V fits, the current sample may not: V first */
    }
    else
    {
        /* Not even the V window fits (DCM at 400 kHz, at the 5 V start):
         * the latest V window that ends inside the interval, as far from
         * the edge before it as the interval allows. */
        v0 = (s + len > guard + vwin) ? (s + len - guard - vwin) : s;
    }
    uint32_t trig = (v0 >= off_v) ? (v0 - off_v) : (v0 + per - off_v);
    if (trig >= per) { trig -= per; }
    if (trig < BUCK_CCM_MIN_COMPARE)       { trig = BUCK_CCM_MIN_COMPARE; }
    if (trig > per - BUCK_CCM_MIN_COMPARE) { trig = per - BUCK_CCM_MIN_COMPARE; }
    return trig;
}

/** Synchronized ADC trigger in CCM: adc_sync_place over Q1's on-interval
 *  and Q2's (up to the period boundary, so clear of the Q4 refresh at its
 *  start).  Bench knob (2026-10-23): regulator_adc_phase_sel 1 or 2 forces
 *  Q1's or Q2's interval with the kept V window centered at
 *  regulator_adc_phase_permille of it. */
volatile uint8_t  regulator_adc_phase_sel      = 0u;
volatile uint16_t regulator_adc_phase_permille = 500u;
static uint32_t adc_sync_ccm_trigger_ticks_iv(uint32_t q1s, uint32_t q1e, uint32_t q2s, uint32_t q2e,
                                              uint32_t per_ticks)
{
    if (regulator_adc_phase_sel == 0u)
    {
        return adc_sync_place(per_ticks, q1s, q1e, q2s, q2e);
    }
    const uint32_t len1 = q1e - q1s;
    const uint32_t len2 = (q2e > q2s) ? (q2e - q2s) : 0u;
    const uint8_t sel = regulator_adc_phase_sel;
    const bool use_q1 = (sel == 1u);
    const uint32_t s = use_q1 ? q1s : q2s;
    const uint32_t len = use_q1 ? len1 : len2;
    uint32_t pm = regulator_adc_phase_permille;
    if (pm > 1000u) { pm = 1000u; }
    const uint32_t center = s + (len * pm) / 1000u;
    const uint32_t lead = HRTIM_NS_TO_TICKS_RT(ADC_SYNC_LATENCY_NS + ADC_SYNC_V_START_NS + ADC_SYNC_V_SAMPLE_NS / 2u);
    /* A target early in the period triggers in the previous one (the scan
     * is periodic).  Clamping it to the period start instead put the kept
     * sample across Q1's turn-off at duty 0.5: the reading stepped +1.7 V
     * and latched SW_OVP on a 9 -> 20 V ramp (2026-10-23, double scans). */
    uint32_t trig = (center >= lead) ? (center - lead) : (center + per_ticks - lead);
    if (trig < BUCK_CCM_MIN_COMPARE)             { trig = BUCK_CCM_MIN_COMPARE; }
    if (trig > per_ticks - BUCK_CCM_MIN_COMPARE) { trig = per_ticks - BUCK_CCM_MIN_COMPARE; }
    return trig;
}

static uint32_t adc_sync_ccm_trigger_ticks(const BuckCcmTiming *t, uint32_t per_ticks)
{
    return adc_sync_ccm_trigger_ticks_iv(t->a_cmp4, t->a_cmp2, t->c_cmp2, per_ticks, per_ticks);
}

/** Period for a mode (see above). */
static uint32_t mode_period_ticks(RegulatorMode mode)
{
    if (mode == REGULATOR_MODE_BUCK && regulator_ccm_enable && regulator_buck_fsw_khz == 400u)
    {
        return BUCK_PERIOD_COUNTS_400;
    }
    return HRTIM_PERIOD_COUNTS;
}

/** Outputs must be off.  Timers A-D to the mode's period (preloaded: the
 *  caller's hrtim_update_now() transfers it; the mode's leg functions set
 *  the compares that depend on it); hrtim_restart_counters() then aligns
 *  everything.  Change regulator_ccm_enable or regulator_buck_fsw_khz while
 *  IDLE: the period follows them only here. */
static void hrtim_set_switching_period(RegulatorMode mode)
{
    const uint32_t per = mode_period_ticks(mode);
    sw_period_ticks = per;
    sw_period_ns    = (per * 1000u) / BUCK_CCM_TICKS_PER_US;
    regulator_fsw_khz = (uint16_t)(1000000u / sw_period_ns);
    const uint32_t idx[4] = { HRTIM_TIMERINDEX_TIMER_A, HRTIM_TIMERINDEX_TIMER_B,
                              HRTIM_TIMERINDEX_TIMER_C, HRTIM_TIMERINDEX_TIMER_D };
    for (uint32_t k = 0u; k < 4u; k++)
    {
        HRTIM1->sTimerxRegs[idx[k]].PERxR = per;
    }
    /* Timer E: same period as A, so the sawtooth resets at A's period start
     * (CMP2 = PCMC_RAMP_STEP_TICKS is the same at 200 and 400 kHz). */
    HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_E].PERxR = per;
    HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_C].CMP4xR = adc_sync_dcm_trigger_ticks(per);
}

/** Reset the master and Timers A-D together (outputs off): Timer A's period
 *  start returns to the master's, where the ADC trigger is placed. */
static void hrtim_restart_counters(void)
{
    HRTIM1->sCommonRegs.CR2 |= HRTIM_CR2_MRST | HRTIM_CR2_TARST | HRTIM_CR2_TBRST |
                               HRTIM_CR2_TCRST | HRTIM_CR2_TDRST | HRTIM_CR2_TERST;
}

/** Write one CCM edge set (preloaded; the caller holds or forces the update). */
static void hrtim_write_ccm_timing(const BuckCcmTiming *t)
{
    HRTIM_Timerx_TypeDef *ta = &HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_A];
    HRTIM_Timerx_TypeDef *tb = &HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_B];
    ta->CMP4xR = t->a_cmp4;
    ta->CMP1xR = t->a_cmp4 + HRTIM_BLANKING_TICKS_BUCK;
    ta->CMP2xR = t->a_cmp2;
    ta->CMP3xR = t->a_cmp3;
    HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_C].CMP2xR = t->c_cmp2;
    HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_C].CMP3xR = HRTIM_CMP_PARKED;
    tb->PERxR  = t->b_per;
    tb->CMP2xR = t->b_cmp2;
    tb->CMP3xR = t->b_cmp3;
    tb->CMP4xR = t->b_cmp4;
    tb->SETx1R = HRTIM_SET1R_CMP4;
    tb->RSTx1R = HRTIM_RST1R_CMP2;
    tb->SETx2R = HRTIM_SET2R_PER;
    tb->RSTx2R = HRTIM_RST2R_CMP3;
    HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_D].CMP3xR = HRTIM_CMP_PARKED;
    HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_D].CMP4xR = HRTIM_CMP_PARKED;
    HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_C].CMP4xR =
        adc_sync_ccm_trigger_ticks(t, ta->PERxR);   /* the synchronized ADC scan */
}

/** Write one boost or band CCM edge set (buck_ccm.h; preloaded, the caller
 *  holds the update).  Timer C's Q2 events and Timer D's Q3 events are
 *  parked: the legs run from Timer A and B compares only.  Timer B CMP1
 *  (the blanking end) covers Q4's turn-on at the period start and Q1's
 *  after the refresh: the DCM value, later when band CCM's Q1 turns on
 *  later (the exit writes the DCM value back). */
#define TB_CMP1_DCM (DCM_PULSE_START_TICKS + HRTIM_BLANKING_TICKS_BOOST)   /* Timer B blanking end, DCM */
static void hrtim_write_boost_ccm_timing(const BoostCcmTiming *t)
{
    HRTIM_Timerx_TypeDef *ta = &HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_A];
    HRTIM_Timerx_TypeDef *tb = &HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_B];
    ta->CMP2xR = t->a_cmp2;
    ta->CMP3xR = t->a_cmp3;
    ta->CMP4xR = t->a_cmp4;
    ta->SETx1R = HRTIM_SET1R_CMP4;
    ta->RSTx1R = HRTIM_RST1R_PER;
    ta->SETx2R = HRTIM_SET2R_CMP2;
    ta->RSTx2R = HRTIM_RST2R_CMP3;
    tb->PERxR  = ta->PERxR;
    tb->CMP2xR = t->b_cmp2;
    tb->CMP3xR = t->b_cmp3;
    tb->CMP4xR = t->b_cmp4;
    {
        const uint32_t blank = t->a_cmp4 + HRTIM_BLANKING_TICKS_BUCK;
        tb->CMP1xR = (blank > TB_CMP1_DCM) ? blank : TB_CMP1_DCM;
    }
    tb->SETx2R = HRTIM_SET2R_PER;
    tb->RSTx2R = HRTIM_RST2R_CMP2 | HRTIM_RST2R_EXTVNT4;
    tb->SETx1R = HRTIM_SET1R_CMP3;
    tb->RSTx1R = HRTIM_RST1R_CMP4;
    HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_C].CMP2xR = HRTIM_CMP_PARKED;
    HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_C].CMP3xR = HRTIM_CMP_PARKED;
    HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_D].CMP3xR = HRTIM_CMP_PARKED;
    HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_D].CMP4xR = HRTIM_CMP_PARKED;
    /* The scan in Q4's pulse after Q1 is back on, or in Q3's interval
     * after it (band: Q4 may end first); regulator_adc_phase_sel 1 / 2 pick
     * one, as in buck. */
    const uint32_t q3s = (t->a_cmp4 > t->b_cmp3) ? t->a_cmp4 : t->b_cmp3;
    HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_C].CMP4xR =
        adc_sync_ccm_trigger_ticks_iv(t->a_cmp4, t->b_cmp2, q3s, t->b_cmp4, ta->PERxR);
}

/** Bench CCM PWM is running (regulator_bench_ccm_pwm); restored differently. */
static bool bench_ccm = false;

/** CCM_EXIT_DCM_ADD_MA at v_out_mv, linear between, held past the ends. */
static int32_t ccm_exit_dcm_add_ma(uint32_t v_out_mv)
{
    static const int32_t mv[] = CCM_EXIT_DCM_ADD_MV, ma[] = CCM_EXIT_DCM_ADD_MA;
    const uint32_t n = sizeof(mv) / sizeof(mv[0]);
    if ((int32_t)v_out_mv <= mv[0]) { return ma[0]; }
    for (uint32_t k = 1u; k < n; k++)
    {
        if ((int32_t)v_out_mv <= mv[k])
        {
            return ma[k - 1u] + ((ma[k] - ma[k - 1u]) * ((int32_t)v_out_mv - mv[k - 1u])) / (mv[k] - mv[k - 1u]);
        }
    }
    return ma[n - 1u];
}

/** CCM handover: with Timers A-D's update held, the edges written so far
 *  are released, and once Timer A has rolled over and taken them (its UPD
 *  flag) the update is held again for the next set, so the first set runs
 *  exactly one period.  At most two periods; false (and counted) if Timer A
 *  did not update. */
/** Wait (at most two periods) for Timer A's next update. */
static void hrtim_wait_timer_a_update(void)
{
    HRTIM_Timerx_TypeDef *ta = &HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_A];
    ta->TIMxICR = HRTIM_TIMICR_UPDC;
    const uint32_t t0 = DWT->CYCCNT, lim = (2u * sw_period_ns * (SYSCLK_HZ / 1000000u)) / 1000u;
    while ((ta->TIMxISR & HRTIM_TIMISR_UPD) == 0u)
    {
        if ((DWT->CYCCNT - t0) > lim) { regulator_ccm_handover_timeouts++; break; }
    }
}

static bool hrtim_release_one_period(void)
{
    HRTIM_Timerx_TypeDef *ta = &HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_A];
    ta->TIMxICR = HRTIM_TIMICR_UPDC;
    HRTIM1->sCommonRegs.CR1 &= ~HRTIM_TIMER_ABCD_UDIS;
    const uint32_t t0 = DWT->CYCCNT, lim = (2u * sw_period_ns * (SYSCLK_HZ / 1000000u)) / 1000u;
    bool ok = true;
    while ((ta->TIMxISR & HRTIM_TIMISR_UPD) == 0u)
    {
        if ((DWT->CYCCNT - t0) > lim) { ok = false; regulator_ccm_handover_timeouts++; break; }
    }
    HRTIM1->sCommonRegs.CR1 |= HRTIM_TIMER_ABCD_UDIS;
    return ok;
}

/**
 * peak_mode_tracked_cycle — modes 1 and 2 (buck CCM peak current mode), one PID cycle (step 6c; under the
 * caller's update hold).  Q4 refreshes in the first of every two periods (ccm_timing_cfg): IL_MON is held then,
 * so Timer B CMP1 (TIMEVNT1 in Q1's reset, Timer B's first half only) ends that period's pulse at the tracked
 * on-time; in the second COMP1 does (EEV4).  The tracked on-time follows Q1's turn-off in periods with no
 * refresh: Timer B's CPT1, which DMA copies into a two-slot ring each period (pcmc_ccm_capture_dma_init).  A
 * register read here would be at one fixed phase of the switching period for a whole run (TIM7's 50 us is ten
 * periods of the same clock), so it saw one kind of period only (bench 2026-11-22: tracking stalled)
 * (pcmc_ccm_capture/track).  The CMP2 backstop is it plus max(margin, 1/8) (pcmc_ccm_backstop); Q2 turns on a
 * dead time after the backstop as in the duty law, so Q1 and Q2 never overlap whichever event ends Q1.  The
 * command sets the sawtooth.  Mode 3 is peak_mode_de_cycle.
 */
static void peak_mode_tracked_cycle(const BuckCcmTimingCfg *cfg, float i_cmd_ma, uint32_t v_in_mv,
                                    uint32_t v_out_mv, PcmcCcmCmd *cmd)
{
    HRTIM_Timerx_TypeDef *ta = &HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_A];
    HRTIM_Timerx_TypeDef *tb = &HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_B];
    const uint32_t margin = buck_ccm_ticks(regulator_pcmc_ccm_margin_ns);
    const uint32_t max_on = buck_ccm_ticks(buck_ccm_max_on_ns(cfg));
    const uint32_t min_on = buck_ccm_ticks(cfg->min_on_ns);
    const uint32_t n_per  = cfg->refresh_interval_ns / cfg->period_ns;   /* Timer B's period in periods (cfg_valid) */
    if (!pcmc_ccm_was)
    {
        /* from the duty law: its on-time and the edges it wrote last cycle */
        pcmc_ccm_track_ticks = ccm_state.t_on_ticks;
        pcmc_ccm_a4_ticks    = buck_ccm_ticks(cfg->pulse_start_ns);
        pcmc_ccm_bs_ticks    = pcmc_ccm_a4_ticks + ccm_state.t_on_ticks;
    }
    else
    {
        /* the ring's newer slot first (CNDTR: transfers left before the DMA wraps to slot 0) */
        const uint32_t newest = (3u - (PCMC_CPT_DMA_CH->CNDTR & 3u)) % 2u;
        uint32_t meas = 0u;
        bool hit = false;
        bool got = pcmc_ccm_capture(pcmc_ccm_cpt_ring[newest] & 0xFFFFu, sw_period_ticks, n_per, pcmc_ccm_a4_ticks,
                                    pcmc_ccm_bs_ticks, &meas, &hit);
        if (!got)
        {
            got = pcmc_ccm_capture(pcmc_ccm_cpt_ring[newest ^ 1u] & 0xFFFFu, sw_period_ticks, n_per,
                                   pcmc_ccm_a4_ticks, pcmc_ccm_bs_ticks, &meas, &hit);
        }
        if (got)
        {
            regulator_pcmc_ccm_samples++;
            if (hit) { regulator_pcmc_ccm_bs_hits++; }
            regulator_pcmc_ccm_meas_ns = (uint16_t)((meas * 1000u) / BUCK_CCM_TICKS_PER_US);
            pcmc_ccm_track_ticks = pcmc_ccm_track(pcmc_ccm_track_ticks, meas);
        }
    }
    if (pcmc_ccm_track_ticks < min_on) { pcmc_ccm_track_ticks = min_on; }
    if (pcmc_ccm_track_ticks > max_on) { pcmc_ccm_track_ticks = max_on; }
    BuckCcmTiming t;
    buck_ccm_timing_ticks(cfg, pcmc_ccm_backstop(pcmc_ccm_track_ticks, margin), &t);   /* clamped to [min, max] */
    hrtim_write_ccm_timing(&t);
    tb->CMP1xR = t.a_cmp4 + pcmc_ccm_track_ticks;                     /* <= t.a_cmp2 */
    ta->RSTx1R = HRTIM_OUTPUTRESET_EEV_4 | HRTIM_RST1R_CMP2 | HRTIM_RST1R_TIMEVNT1;
    const uint32_t ton_ns = (pcmc_ccm_track_ticks * 1000u) / BUCK_CCM_TICKS_PER_US;
    /* COMP1 masked through the refresh pulse; up to regulator_pcmc_ccm_leb_max_ns of tracked on-time, Q1's
     * leading-edge blanking instead (TA CMP1, every period: the refresh pulse is then over before IL_MON's
     * hold releases). */
    timer_a_eev4_filter((ton_ns <= regulator_pcmc_ccm_leb_max_ns) ? EEV4_FLTR_TA_CMP1 : EEV4_FLTR_TB_CMP1);
    pcmc_ccm_a4_ticks = t.a_cmp4;
    pcmc_ccm_bs_ticks = t.a_cmp2;
    ccm_state.t_on_ticks = pcmc_ccm_track_ticks;   /* an exit's handover starts from it */
    /* The ripple term's on-time: the volt-second one, T V_out / V_in, not the
     * measured pulse, which the threshold itself moves (a second loop that
     * ran away with the ratchet tracker, bench 2026-11-22). */
    uint32_t t_ff_ns = (v_in_mv > 0u) ? ((sw_period_ns * v_out_mv) / v_in_mv)   /* u32: VPERIOD_PRODUCT_FITS */ : 0u;
    if (t_ff_ns < cfg->min_on_ns)          { t_ff_ns = cfg->min_on_ns; }
    if (t_ff_ns > buck_ccm_max_on_ns(cfg)) { t_ff_ns = buck_ccm_max_on_ns(cfg); }
    float thr_max_a = (float)PEAK_PROTECT_MAX_MA * 1e-3f;
    if (regulator_ccm_peak_ma != 0u && (float)regulator_ccm_peak_ma * 1e-3f < thr_max_a)
    {
        thr_max_a = (float)regulator_ccm_peak_ma * 1e-3f;
    }
    /* Mode 2 (PCMC_CCM_ONLY): COMP1's measured zero, the slope floor and the ramp at the tracked on-time.
     * Mode 1 keeps the constants its takeover was tuned with (the integrator preset at the measured current):
     * with the new ones the average ran ~0.5 A over the command there and V_out went 6.4 -> 7.5 V into
     * SW_OVP in 0.7 ms after the takeover (bench 2026-11-22). */
    const bool only = (regulator_pcmc_ccm >= PCMC_CCM_ONLY);
    pcmc_ccm_command(i_cmd_ma * 1e-3f, (float)v_in_mv * 1e-3f, (float)v_out_mv * 1e-3f,
                     (float)INDUCTOR_VALUE_NH * 1e-9f, (t.a_cmp4 * 1000u) / BUCK_CCM_TICKS_PER_US, t_ff_ns,
                     regulator_pcmc_ccm_delay_ns, thr_max_a,
                     only ? (float)regulator_il_zero_dac : (float)IL_MON_ZERO_DAC_COUNTS, (float)DAC_COUNTS_PER_AMP,
                     (PCMC_RAMP_STEP_TICKS * 1000u) / BUCK_CCM_TICKS_PER_US,
                     only ? (float)regulator_pcmc_ccm_slope_pm * 1e-3f : 0.0f,
                     (only && regulator_pcmc_ccm_ramp_track) ? ton_ns : t_ff_ns, cmd);
    regulator_on_time_ns       = (uint16_t)ton_ns;
    regulator_pcmc_ccm_ton_ns  = (uint16_t)ton_ns;
    regulator_pcmc_ccm_ithr_ma = cmd->i_thr_a * 1e3f;
    regulator_pcmc_ccm_step    = (uint16_t)cmd->step_12p4;
}

/* Mode 3 (peak_mode_de_cycle): the edge numbers, fixed per run; the command's slow half; the on-time, V_in and
 * V_out they were worked out at. */
static bool          pcmc_de_skip_last = false;   /* mode 3 skipped last cycle: its captures are not pulses */
static PcmcDeEdgeCfg pcmc_de_ecfg;
static PcmcCcmPrep   pcmc_de_prep;
static PcmcDeMeas    pcmc_de_meas;               /* COMP1's last on-time, its tracker, the backstop's opening [ticks] */
static uint32_t      pcmc_de_cap       = UINT32_MAX;   /* pcmc_de_cap_ticks at the last threshold [ticks] */
static uint32_t      pcmc_de_shape     = 0u;     /* DCM | Q2 window << 1 | short-pulse blanking << 2 */
static uint32_t      pcmc_de_leb_ticks = 0u;     /* regulator_pcmc_ccm_leb_max_ns */
static uint32_t      pcmc_de_tail_q3_off = 0u;   /* the tail refresh's Q3 turn-off in the period [ticks] */
static uint32_t      pcmc_de_tail_guard_ticks = 0u;
static float         pcmc_de_q1_s      = 0.0f;   /* Q1's turn-on [s]: the ramp's t_r = it + the on-time */
static uint32_t      pcmc_de_vin_at    = 0u;
static uint32_t      pcmc_de_vout_at   = 0u;
static uint8_t       pcmc_de_age       = 0u;
static float         pcmc_de_r_ma      = 0.0f;   /* pcmc_de_avg_to_cmd_ma's half ripple */
static float         pcmc_de_fl_ma     = 0.0f;   /* pcmc_de_floor_cmd_ma */
static inline uint32_t absdiff_u32(uint32_t a, uint32_t b) { return (a > b) ? a - b : b - a; }

/* Where COMP1's ramp reaches the threshold (pcmc_ccm_prep's t_ramp_ns), after Q1's turn-on [ns]: the slow tracker of
 * the pulses COMP1 ended (pcmc_ccm_track, 1/4 a capture; bench 2026-11-22 for 5 V DCM, where T V_out / V_in put the
 * command 0.3-0.5 A off).  Not the last pulse itself: at 0.8 m2 the ramp carries about 0.8 of that pulse's width into
 * the next, and in CCM the on-time drifted 3.97 -> 4.56 us while the command fell and V_out rose to 22.4 V.  Nor T
 * V_out / V_in in CCM: there the dead times add duty, the duty law ran 3.91 us against 4.29, and the ramp sat 1.2 A
 * high, more than the PI's floor let it take back (bench 2026-12-06, 21 V entry from the duty law's CCM).
 * regulator_pcmc_ccm_ramp_track 0: T V_out / V_in. */
static uint32_t pcmc_de_ramp_ns(uint32_t t_ff_ns)
{
    if (!regulator_pcmc_ccm_ramp_track) { return t_ff_ns; }
    uint32_t tr = pcmc_de_meas.track;
    if (tr < pcmc_de_ecfg.min_on) { tr = pcmc_de_ecfg.min_on; }
    if (tr > pcmc_de_ecfg.max_on) { tr = pcmc_de_ecfg.max_on; }
    return (tr * 1000u) / BUCK_CCM_TICKS_PER_US;
}

/**
 * peak_mode_de_cycle — mode 3 (PCMC_CCM_DE), one PID cycle (step 6c; under the caller's update hold).
 *
 * Every cycle, only COMP1's sawtooth from the PI's command: pcmc_ccm_apply, a few multiplies.
 *
 * The edges come from the pulse COMP1 last ended, as Timer B's CPT1 counted it (pcmc_de_capture): a capture is
 * taken only from a period where IL_MON was clean (any period with the refresh in the DCM tail, the second
 * otherwise).  From it, in ticks (pcmc_de_edges): the CMP2 backstop, DCM or CCM, Q2's diode window, the tail refresh, the ADC scan; and the
 * command's slow half (pcmc_ccm_prep).  Each clean capture rewrites only the edges that follow the on-time (the
 * backstop, Q2's window, the blind pulse's end) and the ramp's t_r.  The whole frame, the tail refresh, the ADC
 * scan and the slow half are worked out again only on a change of shape (DCM <-> CCM, Q2's window on or off, the
 * blanking choice, the discharge reaching the tail refresh), when V_in or V_out moved more than PCMC_DE_V_DB_MV,
 * or after PCMC_DE_REFRESH_CYCLES.  With no clean capture the registers stand: the pulses fly blind on the last
 * measured edges.  With the
 * refresh at the period start, that period's pulse ends at Timer B CMP1 at pcmc_ccm_track of the measurements.
 *
 * `skip` (on the floor over the band) parks Q1 and Q2's window; Q2's and Q4's refreshes keep running.
 */
static void peak_mode_de_cycle(const BuckCcmTimingCfg *cfg, float i_cmd_ma, uint32_t v_in_mv, uint32_t v_out_mv,
                               bool skip, PcmcCcmCmd *cmd)
{
    HRTIM_Timerx_TypeDef *ta = &HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_A];
    HRTIM_Timerx_TypeDef *tb = &HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_B];
    HRTIM_Timerx_TypeDef *tc = &HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_C];
    bool redo = !pcmc_ccm_was || (pcmc_de_skip_last && !skip);   /* entry, or back from skipping */
    bool fresh = !pcmc_ccm_was;                                   /* a new on-time to place the edges at */
    if (!pcmc_ccm_was)
    {
        pcmc_de_ecfg.per         = sw_period_ticks;
        pcmc_de_ecfg.a4          = buck_ccm_ticks(cfg->pulse_start_ns);
        pcmc_de_ecfg.min_on      = buck_ccm_ticks(cfg->min_on_ns);
        pcmc_de_ecfg.max_on      = buck_ccm_ticks(buck_ccm_max_on_ns(cfg));
        pcmc_de_ecfg.margin      = buck_ccm_ticks(regulator_pcmc_ccm_margin_ns);
        pcmc_de_ecfg.dt          = buck_ccm_ticks(cfg->dt_ns);
        pcmc_de_ecfg.sr_margin   = buck_ccm_ticks(SR_END_MARGIN_NS);
        pcmc_de_ecfg.sr_window   = buck_ccm_ticks(SR_MIN_WINDOW_NS);
        pcmc_de_ecfg.sr_frac_pct = SR_END_FRACTION_PCT;
        pcmc_de_ecfg.l_nh        = INDUCTOR_VALUE_NH;
        pcmc_de_ecfg.hyst_pct    = PCMC_DE_CCM_HYST_PCT;
        pcmc_de_tail_guard_ticks = buck_ccm_ticks(PCMC_DE_TAIL_GUARD_NS + cfg->dt_ns);
        pcmc_de_leb_ticks        = buck_ccm_ticks(regulator_pcmc_ccm_leb_max_ns);
        /* from the duty law's DCM: its last on-time, same peak */
        /* from the duty law: its last DCM on-time (same peak), or its CCM on-time when it ran CCM (it zeroes the
         * DCM one, which would be stale) */
        pcmc_de_meas.ton   = (pcmc_de_dcm_ton_ns != 0u) ? buck_ccm_ticks(pcmc_de_dcm_ton_ns) : ccm_state.t_on_ticks;
        pcmc_de_meas.track = pcmc_de_meas.ton;
        pcmc_de_meas.open  = 0u;
        pcmc_de_cap        = UINT32_MAX;   /* no threshold yet: the first apply sets it */
        pcmc_ccm_a4_ticks = pcmc_de_ecfg.a4;
        pcmc_ccm_bs_ticks = pcmc_de_ecfg.a4 + ccm_state.t_on_ticks;
    }
    else if (!pcmc_de_skip_last)
    {
        /* the ring's newer slot first (CNDTR: transfers left before the DMA wraps to slot 0) */
        const uint32_t newest = (3u - (PCMC_CPT_DMA_CH->CNDTR & 3u)) % 2u;
        const uint32_t n_per  = cfg->refresh_interval_ns / cfg->period_ns;
        const bool clean1     = (regulator_pcmc_de_tail_ns != 0u);
        uint32_t meas = 0u;
        bool hit = false;
        bool got = pcmc_de_capture(pcmc_ccm_cpt_ring[newest] & 0xFFFFu, sw_period_ticks, n_per, clean1,
                                   pcmc_ccm_a4_ticks, pcmc_ccm_bs_ticks, &meas, &hit);
        if (!got)
        {
            got = pcmc_de_capture(pcmc_ccm_cpt_ring[newest ^ 1u] & 0xFFFFu, sw_period_ticks, n_per, clean1,
                                  pcmc_ccm_a4_ticks, pcmc_ccm_bs_ticks, &meas, &hit);
        }
        if (got)
        {
            regulator_pcmc_ccm_samples++;
            if (hit) { regulator_pcmc_ccm_bs_hits++; hx_m3_flags |= 1u << 6; }
            hx_m3_flags |= 1u << 5;
            /* a backstop-ended pulse is not COMP1's on-time: it opens the backstop a margin, no more */
            pcmc_de_measure(&pcmc_de_meas, meas, hit, pcmc_de_ecfg.margin);
            fresh = true;
        }
    }
    /* The edges at the measured on-time (integer, cheap).  The rest only on a structural change: DCM <-> CCM,
     * Q2's window on or off, the blanking choice, the discharge reaching the tail refresh; or V_in / V_out
     * moved (PCMC_DE_V_DB_MV), or PCMC_DE_REFRESH_CYCLES went by. */
    PcmcDeEdges e;
    /* The backstop from the larger of the last capture and the 1/4 tracker (as extra opening): one early COMP1
     * trip otherwise set the next backstop from that pulse alone, the following PID cycles' pulses ended there
     * (hits, which reopen it one margin per cycle), and V_out dipped 0.4-1 V every few ms (bench 2026-12-07,
     * 12 V: an 812 ns capture among 1130 ns pulses, then ~20 pulses at 900-1020 ns).  The tracker leaves backstop
     * hits out (pcmc_de_measure), so it cannot ratchet.  Q2's timing still follows the last capture. */
    uint32_t de_open = pcmc_de_meas.open;
    if (regulator_pcmc_de_bs_track)
    {
        const uint32_t bs_track = pcmc_ccm_backstop(pcmc_de_meas.track, pcmc_de_ecfg.margin);
        const uint32_t bs_meas  = pcmc_ccm_backstop(pcmc_de_meas.ton, pcmc_de_ecfg.margin);
        if (bs_track > bs_meas) { de_open += bs_track - bs_meas; }
    }
    pcmc_de_edges(&pcmc_de_ecfg, pcmc_de_meas.ton, de_open, pcmc_de_cap, v_in_mv, v_out_mv,
                  regulator_ccm_i_avg_ma, !regulator_pcmc_de_dcm, &e);
    const uint32_t shape = (e.dcm ? 1u : 0u) | ((e.q2_off != 0u) ? 2u : 0u) | ((e.t_on <= pcmc_de_leb_ticks) ? 4u : 0u);
    if (++pcmc_de_age >= PCMC_DE_REFRESH_CYCLES) { redo = true; }
    redo = redo || shape != pcmc_de_shape ||
           (regulator_pcmc_de_tail_ns != 0u && e.zero + pcmc_de_tail_guard_ticks > pcmc_de_tail_q3_off) ||
           absdiff_u32(v_in_mv, pcmc_de_vin_at) > PCMC_DE_V_DB_MV || absdiff_u32(v_out_mv, pcmc_de_vout_at) > PCMC_DE_V_DB_MV;
    if (redo)
    {
        pcmc_de_age     = 0u;
        hx_m3_flags    |= 1u << 7;
        pcmc_de_shape   = shape;
        pcmc_de_vin_at  = v_in_mv;
        pcmc_de_vout_at = v_out_mv;
        const uint32_t ton_ns   = (e.t_on * 1000u) / BUCK_CCM_TICKS_PER_US;
        const uint32_t q1_on_ns = (pcmc_de_ecfg.a4 * 1000u) / BUCK_CCM_TICKS_PER_US;
        pcmc_de_q1_s      = (float)q1_on_ns * 1e-9f;
        pcmc_de_leb_ticks = buck_ccm_ticks(regulator_pcmc_ccm_leb_max_ns);

        /* the command's slow half: the ripple term at T V_out / V_in (pcmc_ccm_command), the ramp at the
         * measured on-time */
        uint32_t t_ff_ns = (v_in_mv > 0u) ? ((sw_period_ns * v_out_mv) / v_in_mv)   /* u32: VPERIOD_PRODUCT_FITS */ : 0u;
        if (t_ff_ns < cfg->min_on_ns)          { t_ff_ns = cfg->min_on_ns; }
        if (t_ff_ns > buck_ccm_max_on_ns(cfg)) { t_ff_ns = buck_ccm_max_on_ns(cfg); }
        float thr_max_a = (float)PEAK_PROTECT_MAX_MA * 1e-3f;
        if (regulator_ccm_peak_ma != 0u && (float)regulator_ccm_peak_ma * 1e-3f < thr_max_a)
        {
            thr_max_a = (float)regulator_ccm_peak_ma * 1e-3f;
        }
        pcmc_ccm_prep((float)v_in_mv * 1e-3f, (float)v_out_mv * 1e-3f, (float)INDUCTOR_VALUE_NH * 1e-9f, q1_on_ns,
                      t_ff_ns, regulator_pcmc_ccm_delay_ns, thr_max_a, (float)regulator_il_zero_dac,
                      (float)DAC_COUNTS_PER_AMP, (PCMC_RAMP_STEP_TICKS * 1000u) / BUCK_CCM_TICKS_PER_US,
                      (float)regulator_pcmc_ccm_slope_pm * 1e-3f, pcmc_de_ramp_ns(t_ff_ns), &pcmc_de_prep);
        pcmc_de_r_ma  = pcmc_de_half_ripple_ma(v_in_mv, v_out_mv, t_ff_ns);
        pcmc_de_fl_ma = pcmc_de_floor_cmd_ma(v_in_mv, v_out_mv, t_ff_ns);

        /* the frame at the measured edges, then mode 3's changes to it */
        BuckCcmTiming t;
        buck_ccm_timing_ticks(cfg, e.backstop - pcmc_de_ecfg.a4, &t);   /* a_cmp2 = e.backstop */
        hrtim_write_ccm_timing(&t);
        /* The blind period (refresh at the period start) ends Q1 at the tracked on-time, not the last measured
         * one: in CCM a full copy alternates the pair's pulses (pcmc_ccm_track, bench 2026-11-22). */
        uint32_t blind = pcmc_de_meas.track;
        if (blind < pcmc_de_ecfg.min_on)                { blind = pcmc_de_ecfg.min_on; }
        if (pcmc_de_ecfg.a4 + blind > e.backstop)       { blind = e.backstop - pcmc_de_ecfg.a4; }
        tb->CMP1xR = pcmc_de_ecfg.a4 + blind;
        ta->RSTx1R = HRTIM_OUTPUTRESET_EEV_4 | HRTIM_RST1R_CMP2 | HRTIM_RST1R_TIMEVNT1;
        uint32_t eev4_filter = (ton_ns <= regulator_pcmc_ccm_leb_max_ns) ? EEV4_FLTR_TA_CMP1 : EEV4_FLTR_TB_CMP1;
        /* DCM: Q2 as a diode, off at SR_END_FRACTION_PCT of the discharge less SR_END_MARGIN_NS (the body diode
         * takes the rest), or not on at all with no room; Q2's period-start refresh shrinks to the duty law's
         * BOOTSTRAP_REFRESH_NS (Q3 is on, so a longer one drives L1 negative).  CCM: the frame stands. */
        if (e.dcm)
        {
            if (e.q2_off != 0u) { tc->CMP3xR = e.q2_off; }
            else                { tc->CMP2xR = HRTIM_CMP_PARKED; tc->CMP3xR = HRTIM_CMP_PARKED; }
            if (BOOTSTRAP_REFRESH_TICKS + pcmc_de_ecfg.dt <= t.a_cmp4) { ta->CMP3xR = BOOTSTRAP_REFRESH_TICKS; }
        }
        /* DCM: Q4's refresh in the tail of Timer B's last period (pcmc_de_tail_refresh_ns), after L1's current
         * is back at 0 and IL_MON's hold-off before the next pulse, so no pulse is blind: COMP1 ends both
         * periods' pulses behind Q1's own blanking, and Timer B CMP1 turns Q4 on instead of ending Q1. */
        uint32_t tail_ns = 0u;
        if (e.dcm && regulator_pcmc_de_tail_enable)
        {
            const uint32_t zero_ns = (e.zero * 1000u) / BUCK_CCM_TICKS_PER_US;
            tail_ns = pcmc_de_tail_refresh_ns(cfg->period_ns, q1_on_ns, zero_ns, cfg->refresh_ns, cfg->dt_ns,
                                              regulator_pcmc_de_holdoff_ns, PCMC_DE_TAIL_GUARD_NS,
                                              PCMC_DE_TAIL_HYST_NS, regulator_pcmc_de_tail_ns != 0u);
            if (tail_ns != 0u)
            {
                const uint32_t base   = t.b_per - sw_period_ticks;                    /* Timer B's last period */
                const uint32_t q3_off = buck_ccm_ticks(tail_ns - cfg->dt_ns);
                const uint32_t q3_on  = buck_ccm_ticks(tail_ns + cfg->refresh_ns + cfg->dt_ns);
                pcmc_de_tail_q3_off = q3_off;
                tb->CMP2xR = base + q3_off;
                tb->CMP1xR = base + buck_ccm_ticks(tail_ns);
                tb->CMP3xR = base + buck_ccm_ticks(tail_ns + cfg->refresh_ns);
                tb->CMP4xR = base + q3_on;
                tb->SETx2R = HRTIM_SET2R_CMP1;
                ta->RSTx1R = HRTIM_OUTPUTRESET_EEV_4 | HRTIM_RST1R_CMP2;
                eev4_filter = EEV4_FLTR_TA_CMP1;
                /* the ADC scan clear of the refresh in every period: after the discharge's ring, or after it */
                tc->CMP4xR = adc_sync_place(sw_period_ticks, e.zero + buck_ccm_ticks(ADC_SYNC_RING_NS), q3_off,
                                            q3_on, sw_period_ticks);
            }
        }
        timer_a_eev4_filter(eev4_filter);
        pcmc_ccm_a4_ticks           = pcmc_de_ecfg.a4;
        pcmc_ccm_bs_ticks           = e.backstop;
        ccm_state.t_on_ticks        = e.t_on;   /* an exit's handover starts from it */
        regulator_pcmc_de_dcm       = e.dcm ? 1u : 0u;
        regulator_pcmc_de_q2_off_ns = (uint16_t)((e.q2_off * 1000u) / BUCK_CCM_TICKS_PER_US);
        regulator_pcmc_de_tail_ns   = (uint16_t)tail_ns;
        regulator_pcmc_ccm_meas_ns  = (uint16_t)ton_ns;
        regulator_on_time_ns        = (uint16_t)ton_ns;
        regulator_pcmc_ccm_ton_ns   = (uint16_t)ton_ns;
    }
    else if (fresh)
    {
        /* the same shape: the measured edges only */
        ta->CMP2xR = e.backstop;
        if (!e.dcm || e.q2_off != 0u) { tc->CMP2xR = e.backstop + pcmc_de_ecfg.dt; }
        if (e.q2_off != 0u)           { tc->CMP3xR = e.q2_off; }
        if (regulator_pcmc_de_tail_ns == 0u)
        {
            uint32_t blind = pcmc_de_meas.track;
            if (blind < pcmc_de_ecfg.min_on)          { blind = pcmc_de_ecfg.min_on; }
            if (pcmc_de_ecfg.a4 + blind > e.backstop) { blind = e.backstop - pcmc_de_ecfg.a4; }
            tb->CMP1xR = pcmc_de_ecfg.a4 + blind;
        }
        if (regulator_pcmc_ccm_ramp_track)
        {
            pcmc_de_prep.t_r = pcmc_de_q1_s + (float)pcmc_de_ramp_ns(0u) * 1e-9f;
        }
        pcmc_ccm_bs_ticks    = e.backstop;
        ccm_state.t_on_ticks = e.t_on;
        const uint32_t ton_ns = (e.t_on * 1000u) / BUCK_CCM_TICKS_PER_US;
        regulator_pcmc_ccm_meas_ns  = (uint16_t)ton_ns;
        regulator_on_time_ns        = (uint16_t)ton_ns;
        regulator_pcmc_ccm_ton_ns   = (uint16_t)ton_ns;
        regulator_pcmc_de_q2_off_ns = (uint16_t)((e.q2_off * 1000u) / BUCK_CCM_TICKS_PER_US);
    }
    /* every cycle: the average-current command -> COMP1's command (pcmc_de_avg_to_cmd_ma), at least the floor's
     * (pcmc_de_floor_cmd_ma), -> the sawtooth */
    float i = pcmc_de_avg_to_cmd_ma(i_cmd_ma, pcmc_de_r_ma);
    if (i < pcmc_de_fl_ma) { i = pcmc_de_fl_ma; }
    pcmc_ccm_apply(&pcmc_de_prep, i * 1e-3f, cmd);
    /* the next backstop's bound: L1 from 0 A to PCMC_DE_CAP_PCT of this threshold + PCMC_DE_CAP_ALLOW_MA at the
     * measured slope, + margin; only when the edges move (a capture or a full recompute) */
    if (fresh || redo || pcmc_de_cap == UINT32_MAX)
    {
        const uint32_t cap = pcmc_de_cap_ticks(cmd->i_thr_a * ((float)PCMC_DE_CAP_PCT * 0.01f), v_in_mv, v_out_mv,
                                               (float)INDUCTOR_VALUE_NH * 1e-9f, (float)PCMC_DE_CAP_ALLOW_MA * 1e-3f);
        pcmc_de_cap = (cap > UINT32_MAX - pcmc_de_ecfg.margin) ? UINT32_MAX : cap + pcmc_de_ecfg.margin;
    }
    /* Skipping (DCM only): no Q1 pulse and no Q2 window, which with Q3 on would drive L1 negative; Q2's
     * period-start refresh stays for Q1's bootstrap, Q4's for Q3's. */
    skip = skip && regulator_pcmc_de_dcm;
    if (skip)
    {
        ta->CMP4xR = HRTIM_CMP_PARKED;
        ta->CMP1xR = HRTIM_CMP_PARKED;
        tc->CMP2xR = HRTIM_CMP_PARKED;
        tc->CMP3xR = HRTIM_CMP_PARKED;
        regulator_pcmc_de_skip_cycles++;
    }
    regulator_pcmc_de_skip_active = skip ? 1u : 0u;
    pcmc_de_skip_last = skip;
    regulator_pcmc_ccm_ithr_ma = cmd->i_thr_a * 1e3f;
    regulator_pcmc_ccm_step    = (uint16_t)cmd->step_12p4;
}

static void ccm_leave(RegulatorCcmExit why)
{
    if (regulator_ccm_active)
    {
        regulator_ccm_exits++;
        regulator_ccm_exit_reason = (uint8_t)why;
        const uint32_t k = regulator_ccm_exit_log_index % 8u;
        regulator_ccm_exit_log[k][0] = HAL_GetTick();
        regulator_ccm_exit_log[k][1] = (uint32_t)why | (regulator_ccm_entries << 8);
        regulator_ccm_exit_log_index++;
    }
    regulator_ccm_active = 0u;
    regulator_ccm_kind   = CCM_KIND_NONE;
    ccm_ov_cut_pending   = 0u;
    ccm_hold = CCM_REENTRY_HOLD;
    pcmc_ccm_was = false;              /* peak mode restarts from the duty law */
    regulator_pcmc_ccm_active = 0u;
    timer_a_eev4_filter(EEV4_FLTR_TA_CMP1);
}

_Static_assert(PEAK_PROTECT_COUNTS_BOOST <= PID_OUTPUT_MAX, "PEAK_PROTECT_COUNTS_BOOST over the DAC range");
_Static_assert(PEAK_PROTECT_COUNTS_BB <= PID_OUTPUT_MAX, "PEAK_PROTECT_COUNTS_BB over the DAC range");
_Static_assert(BUCK_BOOST_ENABLED, "mode selection relies on buck-boost to cross V_in (2026-10-12)");
_Static_assert(!SYNC_RECT_ENABLED, "the current-command modulator (PID ISR step 6) is DCM-only");

/** ISR cost in CPU cycles (DWT CYCCNT, 170 MHz), bring-up instrumentation
 *  (2026-09-28 evening: uwTick ran at 0.02 of real time in boost, the PID
 *  ISR active in every NVIC sample).  [0] last, [1] max, [2] running mean
 *  x16.  pid includes time preempted by the Timer A ISR.  Zero the max with
 *  a debugger write.                                                      */
/* AWD rejects in the current PID period, and times the cap masked the AWD
 * interrupt until the next tick (AWD_MAX_REJECTS_PER_TICK). */
static volatile uint32_t awd_rejects_tick;
volatile uint32_t regulator_awd_masked;
/* The cap itself, live-tunable over SWD (bench/results/2026-12-12/release_tune.py); 0 = no cap.
 * With the cap below AWD_FILTER_SAMPLES a clean crossing is masked before its last filter sample
 * and waits for the next tick's re-arm (up to one PID period, 50 us). */
volatile uint32_t regulator_awd_max_rejects = AWD_MAX_REJECTS_PER_TICK;
volatile uint32_t regulator_cyc_pid[3];
/* PID ISR section profile (2026-12-11, PD loss at PPS 10.6 V: the ISR took 98 % of the CPU for 5 ms).
 * Checkpoints PCP(1..12) between sections, read over SWD (no target CPU):
 *   pid_sec_sum[i]  cycles spent from checkpoint i to the next one reached (i = 0..12)
 *   pid_sec_max[i]  longest single run of section i
 *   pid_cp_max[i]   checkpoint stamps (cycles from entry) of the slowest tick; 0 = not reached
 *   pid_hist[k]     ticks by length, 1 us bins (k = 63: 63 us and over); pid_ticks counts them
 * Write pid_prof_reset = 1 to clear (the next tick does).
 * pid_prof_sections = 1 adds the per-section split (pid_sec_*, pid_cp_max), about 2 us per tick
 * (2026-12-12, PC sampling); 0 (default) keeps only pid_hist, pid_ticks and the slowest tick. */
volatile uint32_t pid_sec_sum[13];
volatile uint32_t pid_sec_max[13];
volatile uint32_t pid_cp_max[14];
volatile uint32_t pid_hist[64];
volatile uint32_t pid_ticks;
volatile uint32_t pid_prof_reset;
volatile uint32_t pid_prof_sections;
volatile uint32_t pid_prof_hold;   /* 1: counters frozen, so a multi-read SWD snapshot is consistent */
static uint32_t pid_cp_now[14];
static uint32_t pid_sections_on;   /* pid_prof_sections, latched at PCP_BEGIN */
volatile uint32_t pid_tick_max;    /* slowest tick [cycles] */
volatile uint64_t pid_tick_sum;    /* all ticks [cycles], for the mean without sections */
#define PCP_BEGIN(c0) do { pid_sections_on = pid_prof_sections; pid_cp_now[0] = (c0);                         \
                           if (pid_sections_on != 0u) {                                                    \
                               for (uint32_t pcp_i = 1u; pcp_i < 14u; pcp_i++) { pid_cp_now[pcp_i] = 0u; } \
                           } } while (0)
#define PCP(i)        do { if (pid_sections_on != 0u) { pid_cp_now[(i)] = DWT->CYCCNT; } } while (0)
#define PCP_END()     pid_prof_end()
static void pid_prof_end(void)
{
    const uint32_t t_end = DWT->CYCCNT;
    pid_cp_now[13] = t_end;
    if (pid_prof_hold != 0u && pid_prof_reset == 0u)
    {
        return;
    }
    if (pid_prof_reset != 0u)
    {
        pid_prof_reset = 0u; pid_prof_hold = 0u; pid_ticks = 0u; pid_tick_max = 0u; pid_tick_sum = 0u;
        for (uint32_t i = 0u; i < 64u; i++) { pid_hist[i] = 0u; }
        for (uint32_t i = 0u; i < 13u; i++) { pid_sec_sum[i] = 0u; pid_sec_max[i] = 0u; }
    }
    uint32_t prev = 0u;   /* index of the last checkpoint reached */
    for (uint32_t i = 1u; i < 14u && pid_sections_on != 0u; i++)
    {
        if (pid_cp_now[i] == 0u) { continue; }
        const uint32_t d = pid_cp_now[i] - pid_cp_now[prev];
        pid_sec_sum[prev] += d;
        if (d > pid_sec_max[prev]) { pid_sec_max[prev] = d; }
        prev = i;
    }
    const uint32_t tick = t_end - pid_cp_now[0];
    uint32_t k = tick / 170u;   /* 1 us at 170 MHz */
    if (k > 63u) { k = 63u; }
    pid_hist[k]++;
    pid_ticks++;
    pid_tick_sum += tick;
    if (tick > pid_tick_max)
    {
        pid_tick_max = tick;
        for (uint32_t i = 0u; i < 14u; i++)
        {
            pid_cp_max[i] = (pid_sections_on != 0u && pid_cp_now[i] != 0u) ? pid_cp_now[i] - pid_cp_now[0] : 0u;
        }
    }
}
volatile uint32_t regulator_cyc_tima[3];
volatile uint32_t regulator_cyc_awd[3];
volatile uint32_t regulator_cyc_vin_poll[3];
static inline void cyc_record(volatile uint32_t *c, uint32_t n)
{
    c[0] = n;
    if (n > c[1]) { c[1] = n; }
    c[2] = c[2] - (c[2] >> 4) + n;   /* mean x16 */
}

/** Last 8 mode changes, for the bench: uwTick, from | to << 8, commanded
 *  mV, filtered V_in mV, V_out mV (estimate).  Index of the next entry.    */
volatile uint32_t regulator_mode_log[8][5];
volatile uint32_t regulator_mode_log_index = 0u;

/** Increment per PID cycle to reach target in SOFT_START_RAMP_MS (§11.2). */
static uint32_t softstart_increment_mv = 0u;

/* =========================================================================
 * Backstop counter
 * =========================================================================*/

/** Consecutive periods in which CMP2 fired before COMP1 (§10.4). */
static volatile uint8_t consecutive_backstop_count = 0u;

/* =========================================================================
 * Internal helper declarations
 * =========================================================================*/

static void hrtim_configure_fault_levels_and_enable(void);
static void hrtim_configure_compare_registers(void);
static void hrtim_enable_period_and_fault_interrupts(void);
static void hrtim_fault_irq_disarm(void);
static void hrtim_fault_irq_rearm(void);
static bool vs_good(void);
static bool is_good(void);
static bool input_path_power_up(RegulatorFaultSource *failure);
static void bench_pwm_restore(void);
static void hrtim_start_timers(void);
static void hrtim_configure_timer_e(void);
static void pcmc_ccm_capture_dma_init(void);
static void dac3_sawtooth_init(void);
static void hrtim_apply_buck_mode_static_leg(void);
static void hrtim_apply_boost_mode_static_leg(void);
static void hrtim_apply_buck_boost_legs(void);
static void hrtim_configure_adc_trigger(void);

/** Outputs the pulse-skip watchdog turns off and on in a mode: the pulse
 *  output(s) and the other leg's bootstrap refresh.  A skipped period
 *  switches nothing: the refresh pulse alone rings L1 against the node
 *  capacitances and pumps the output through the off leg's reverse
 *  conduction (run 31, 29 to 32 V at no load with every pulse skipped).
 *  Buck-boost keeps the Q2 refresh (TA2) that Q1's bootstrap needs, as
 *  buck does.                                                             */
static inline uint32_t skip_outputs(RegulatorMode mode)
{
    /* Q3 (TB1) too: a skipped pulse must not leave a rectifier window that
     * drives current backwards.  Q2's window (TA2) may stay: with the pulse
     * switch and Q3 off it has no current path. */
    if (mode == REGULATOR_MODE_BOOST)      { return HRTIM_OUTPUT_TB2 | HRTIM_OUTPUT_TA2 | HRTIM_OUTPUT_TB1; }
    if (mode == REGULATOR_MODE_BUCK_BOOST) { return HRTIM_OUTPUT_TA1 | HRTIM_OUTPUT_TB2 | HRTIM_OUTPUT_TB1; }
    /* Buck with phase 2 on: the Q4 refresh too.  Alone it rings SW2 up
     * through Q3's body diode and pumps the output: 2026-10-15, rectifier
     * on at 5 V, V_out climbed to the relative OVP (5.52 V) through 1121
     * skip transitions. */
    /* With Q3 held a skipped pulse leaves SW2 at V_out and the Q4 refresh beside Q2's
     * (L1 at 0 V): nothing rings, so Timer B keeps running. */
    if (buck_q3_hold_on) { return HRTIM_OUTPUT_TA1; }
    return HRTIM_OUTPUT_TA1 | (buck_phase2_on ? (HRTIM_OUTPUT_TB1 | HRTIM_OUTPUT_TB2) : 0u);
}

/** Pulsing, with the watchdog window [0, on] (outputs already enabled). */
static void skip_state_reset_pulsing(void)
{
    regulator_pulses_skipped = 0u;
    adc_monitor_awd_window(0u, regulator_skip_raw_threshold);
    ADC1->ISR = ADC_ISR_AWD1;
}
static uint32_t mode_switching_outputs(RegulatorMode mode);
static void hrtim_disable_all_outputs(void);

/**
 * buck_q3_hold_step — regulator_buck_q3_hold in buck DCM (PID ISR, under the
 * UDIS hold, after the cycle's DCM writes).
 *   Timer B PER = 2 T (16-bit PER: 3 T does not fit at 200 kHz, 27200 ticks).
 *   Q4 (TB2): on from Timer B's period start to CMP3 (BOOTSTRAP_REFRESH_TICKS).
 *   Q3 (TB1): on at CMP4 (DCM_PULSE_START_TICKS, a dead time after Q4) to CMP2
 *             (a dead time before Timer B's period end).
 *   Q2 (TA2): its period-start refresh moves from Timer A PER to Timer B CMP1
 *             (TIMEVNT1, the minimum compare): only in the refresh period, beside
 *             Q4, so L1 never sees -V_out across a refresh.  The rectifier window
 *             (TIMEVNT3/4) and the reset at Timer A CMP3 stay.
 * Off again: buck's own legs (hrtim_apply_buck_mode_static_leg) and Timer B's
 * outputs back to the rectifier switch.
 */
static void buck_q3_hold_step(void)
{
    const bool want = regulator_buck_q3_hold && regulator_mode == REGULATOR_MODE_BUCK && !regulator_ccm_active;
    if (want)
    {
        const uint32_t per_b = 2u * sw_period_ticks;
        HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_B].PERxR  = per_b;
        HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_B].CMP1xR = 0x60u;
        HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_B].CMP2xR = per_b - DCM_REFRESH_DEADTIME_TICKS;
        HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_B].CMP3xR = BOOTSTRAP_REFRESH_TICKS;
        HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_B].CMP4xR = DCM_PULSE_START_TICKS;
        HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_B].SETx1R = HRTIM_SET1R_CMP4;
        HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_B].RSTx1R = HRTIM_RST1R_CMP2;
        HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_B].SETx2R = HRTIM_SET2R_PER;
        HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_B].RSTx2R = HRTIM_RST2R_CMP3;
        HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_A].SETx2R = HRTIM_SET2R_TIMEVNT1 | HRTIM_SET2R_TIMEVNT3;
        HRTIM1->sCommonRegs.OENR = HRTIM_OUTPUT_TB1 | HRTIM_OUTPUT_TB2;   /* every cycle: a restart may have left them off */
        buck_q3_hold_on = true;
    }
    else if (buck_q3_hold_on)
    {
        buck_q3_hold_on = false;
        /* Other modes have set their own legs and outputs by now (mode change); only buck reverts. */
        if (regulator_mode == REGULATOR_MODE_BUCK)
        {
            hrtim_apply_buck_mode_static_leg();
            if (!buck_phase2_on) { HRTIM1->sCommonRegs.ODISR = HRTIM_OUTPUT_TB1 | HRTIM_OUTPUT_TB2; }
        }
    }
}

static void change_mode_while_running(RegulatorMode new_mode, uint32_t v_out_mv,
                                      uint32_t voltage_mv);
static void power_path_enable(void);
static void power_path_disable(void);
static RegulatorMode determine_mode_from_voltages(uint32_t v_in_mv, uint32_t v_setpoint_mv,
                                                   uint32_t v_out_mv);
static void enter_fault(RegulatorFaultSource source);
static bool software_safety_checks_pass(uint32_t v_out_mv, uint32_t v_in_mv,
                                         uint32_t v_setpoint_mv, uint32_t ovp_ref_mv,
                                         RegulatorMode mode);
static void record_fault_snapshot(uint32_t v_out_mv, uint32_t v_in_mv, uint32_t v_setpoint_mv);

/* =========================================================================
 * regulator_init
 * =========================================================================*/

void regulator_init(void)
{
    dbg_trig_init();   /* PC10 scope trigger, low (dbg_trig.h) */

    /* --- Step 1: Reconfigure HRTIM output fault levels and enable fault
     *             response on Timer A and Timer B (§5.5, §10.1).
     *  CubeMX sets FaultLevel = NONE and FaultEnable = NONE — this must
     *  be corrected in post-init or faults will not affect the outputs.    */
    hrtim_configure_fault_levels_and_enable();

    /* --- Step 2: Configure HRTIM compare registers (§10.3) ---
     *  CMP1 = blanking window end, CMP2 = backstop, CMP3 = bootstrap end   */
    hrtim_configure_compare_registers();

    /* --- Step 3: DAC3 CH1 sawtooth from Timer E, at 0 (zero current
     *             threshold → safe) --- */
    hrtim_configure_timer_e();
    pcmc_ccm_capture_dma_init();
    dac3_sawtooth_init();

    /* --- Step 4: Start COMP1 (§6.1) --- */
    HAL_COMP_Start(&hcomp1);

    /* Flash prefetch: PREFETCH_ENABLE is 0 in the generated
     * stm32g4xx_hal_conf.h; with 4 wait states at 170 MHz it cut the PID
     * ISR from 12.4 to 11.2 us (bench, 2026-09-28).                       */
    __HAL_FLASH_PREFETCH_BUFFER_ENABLE();

    /* DWT cycle counter for regulator_cyc_* */
    CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
    DWT->CYCCNT = 0u;
    DWT->CTRL  |= DWT_CTRL_CYCCNTENA_Msk;

    /* --- Step 5: Initialise ADC subsystem --- */
    il_sense_ref_init();                       /* IL amp REF up first (IL_SENSE_DIFF) */
    adc_monitor_init();
    adc_monitor_awd_init();                    /* interrupt armed by regulator_start */
    adc_monitor_start_adc1_dma();              /* waits for HRTIM ADC trigger 1 */

    /* --- Step 6: Initialise slope compensation (configures TIM6 rate,
     *             NVIC priority 0, does NOT start TIM6 yet)              --- */
    slope_comp_init();

    /* --- Step 7: Configure TIM7 (PID) for 20 kHz --- */
    TIM7->PSC = TIM7_PRESCALER;
    TIM7->ARR = TIM7_PERIOD_COUNTS;
    TIM7->EGR = TIM_EGR_UG;   /* force update event to load PSC/ARR */

    /* TODO(debug): During bring-up, verify TIM7 period by scoping a GPIO
     * toggled in regulator_pid_tim7_isr().  Expect ~50 µs (20 kHz). */
    HAL_NVIC_SetPriority(TIM7_DAC_IRQn, NVIC_PRIORITY_PID_TIM7, 0u);
    HAL_NVIC_EnableIRQ(TIM7_DAC_IRQn);

    /* --- Step 7b: TIM4, the SWITCH_PULSE reconnect: one-pulse, 1 us ticks,
     *              update interrupt on overflow only (URS) --- */
    __HAL_RCC_TIM4_CLK_ENABLE();
    TIM4->CR1  = TIM_CR1_OPM | TIM_CR1_URS;
    TIM4->PSC  = SWITCH_PULSE_TIM_PSC;
    TIM4->ARR  = 0xFFFFu;
    TIM4->EGR  = TIM_EGR_UG;      /* load PSC; URS keeps UIF clear */
    TIM4->SR   = 0u;
    TIM4->DIER = TIM_DIER_UIE;
    HAL_NVIC_SetPriority(TIM4_IRQn, NVIC_PRIORITY_SWITCH_PULSE_TIM4, 0u);
    HAL_NVIC_EnableIRQ(TIM4_IRQn);

    /* --- Step 8: Initialise PID state and default coefficients (§8.7) --- */
    /* Gains and output limits are recomputed every PID cycle (steps 2, 5). */
    pid_config.kp          = 0.0f;
    pid_config.ki          = 0.0f;
    pid_config.kd          = 0.0f;
    pid_config.dt_seconds  = 1.0f / (float)PID_EXECUTION_RATE_HZ;  /* 50 µs */
    pid_config.output_min  = 0.0f;
    pid_config.output_max  = 0.0f;
    pid_init(&pid_state, &pid_config);

    /* --- Step 9: Enable HRTIM period (Timer A REP) interrupt; route the
     *  fault IRQ in the NVIC but leave FLT1/FLT2 disarmed until RUNNING --- */
    hrtim_enable_period_and_fault_interrupts();

    /* --- Step 10: Start HRTIM counters (outputs stay disabled) --- */
    hrtim_start_timers();

    /* --- Step 11: Apply forced-HIGH to static leg for default mode (BUCK):
     *              CHB1 HIGH, CHB2 LOW via Timer B forced output.
     *  NOTE: Outputs are NOT enabled via OENR here — that happens in
     *        regulator_start().  The forced state is prepared so outputs
     *        can be enabled safely.                                        --- */
    hrtim_apply_buck_mode_static_leg();
    hrtim_update_now();

    /* --- Step 12: Initialise PD interface shared state --- */
    pd_interface_init();

    /* --- Step 13: Power path GPIO — ensure both paths are disabled at init --- */
    HAL_GPIO_WritePin(PIN_INPUT_EN_PORT,  PIN_INPUT_EN_PIN,  GPIO_PIN_RESET);
    OUTPUT_EN_WRITE(GPIO_PIN_RESET);
    OUTPUT_DIS_WRITE(GPIO_PIN_SET);

    /* --- Step 14: Enter IDLE ---
     * The input path is off, so VS_GOOD (FLT1) is low here by design; the
     * fault IRQ stays disarmed until regulator_start() has VS up.  Never
     * overwrite a latched FAULT: regulator_clear_fault() is the only exit.  */
    if (regulator_state != REGULATOR_STATE_FAULT)
    {
        regulator_state = REGULATOR_STATE_IDLE;
    }
}

/* =========================================================================
 * regulator_start
 * =========================================================================*/

/**
 * il_zero_measure — COMP1's trip level with no current in L1 (switching off,
 * before a start): DAC3 CH1 as a plain DAC, a binary search for the lowest code
 * at which COMP1 (IL_MON > DAC) reads low, then the sawtooth configuration
 * back.  Bench 2026-11-22: 2083 against IL_MON_ZERO_DAC_COUNTS 2031, i.e.
 * COMP1 saw 0.42 A more than flowed and peak current mode ran its average
 * that much under the command.  Each code: 4 us to settle, 8 reads, majority.
 * Only CH1's half of DAC3_CR is touched: CH2 is the IL amp's REF (il_sense.h),
 * and switching it off would move the 0 A level being searched for.
 */
#define DAC3_CR_CH2_HALF 0xFFFF0000u
static uint32_t il_zero_measure(void)
{
    /* A part with its 0 A output at 0 V (INA293A1) has no window under its
     * zero, and its output floor is not a trip level to search for. */
    if (IL_MON_ZERO_DAC_COUNTS < IL_ZERO_SEARCH_COUNTS) { return 0u; }
    const uint32_t cr = DAC3->CR;
    const uint32_t us = SYSCLK_HZ / 1000000u;
    DAC3->CR = cr & DAC3_CR_CH2_HALF;
    DAC3->CR = (cr & DAC3_CR_CH2_HALF) | DAC_CR_EN1;
    uint32_t lo = IL_MON_ZERO_DAC_COUNTS - IL_ZERO_SEARCH_COUNTS;   /* COMP1 high here (expected) */
    uint32_t hi = IL_MON_ZERO_DAC_COUNTS + IL_ZERO_SEARCH_COUNTS;   /* and low here */
    uint32_t result = 0u;
    bool ends_ok = true;
    for (uint32_t pass = 0u; pass < 2u; pass++)
    {
        const uint32_t c = pass ? hi : lo;
        DAC3->DHR12R1 = c;
        const uint32_t t0 = DWT->CYCCNT; while ((DWT->CYCCNT - t0) < 4u * us) { }
        uint32_t n = 0u; for (uint32_t k = 0u; k < 8u; k++) { n += (COMP1->CSR >> COMP_CSR_VALUE_Pos) & 1u; }
        if ((pass == 0u && n < 5u) || (pass == 1u && n > 3u)) { ends_ok = false; }
    }
    if (ends_ok)
    {
        while (hi - lo > 1u)
        {
            const uint32_t c = (lo + hi) / 2u;
            DAC3->DHR12R1 = c;
            const uint32_t t0 = DWT->CYCCNT; while ((DWT->CYCCNT - t0) < 4u * us) { }
            uint32_t n = 0u; for (uint32_t k = 0u; k < 8u; k++) { n += (COMP1->CSR >> COMP_CSR_VALUE_Pos) & 1u; }
            if (n >= 5u) { lo = c; } else { hi = c; }
        }
        /* A crossing at the window's edge is the edge, not a zero: with the MCP6C02
         * the unpowered-VIP level lands there (bench 2026-12-08, 1989 of 1988..2068). */
        const bool at_edge = (hi <= IL_MON_ZERO_DAC_COUNTS - IL_ZERO_SEARCH_COUNTS + 1u) ||
                             (lo >= IL_MON_ZERO_DAC_COUNTS + IL_ZERO_SEARCH_COUNTS - 1u);
        result = at_edge ? 0u : hi;
    }
    DAC3->CR = cr & DAC3_CR_CH2_HALF;
    DAC3->CR = cr & ~DAC_CR_EN1;
    DAC3->CR = cr;
    return result;
}

void regulator_start(void)
{
    /* Guard: only start from IDLE, and not while bench PWM owns the outputs */
    if (regulator_state != REGULATOR_STATE_IDLE || regulator_bench_pwm_active)
    {
        return;
    }

    /* Guard: valid setpoint required */
    uint32_t voltage_mv = target_voltage_mv;
    if (voltage_mv < SETPOINT_MIN_MV || voltage_mv > SETPOINT_MAX_MV)
    {
        return;
    }


    /* --- Enable input path FIRST so VS_MON sees the real supply voltage ---
     * INPUT_EN (and OUTPUT_EN) must be asserted before ADC2 can measure a
     * valid V_in.  Allow ≥ 2 ms for the voltage-divider network to settle
     * and for at least one ADC2 conversion to complete before reading back.
     * Called here in task context so HAL_Delay() is safe.                  */
    power_path_enable();

    /* Wait for the ADM1270 to bring VS up (VS_GOOD) with IS_GOOD high.
     * Until then FLT1 is legitimately asserted, so the fault IRQ stays
     * disarmed; failing here latches FAULT (input path dropped).           */
    RegulatorFaultSource input_failure;
    if (!input_path_power_up(&input_failure))
    {
        enter_fault(input_failure);
        return;
    }
    /* COMP1's 0 A level, for peak current mode's threshold (switching still off) */
    {
        const uint32_t z = il_zero_measure();
        regulator_il_zero_meas = (uint16_t)z;
        if (z != 0u) { regulator_il_zero_dac = (uint16_t)z; }
    }
    HAL_Delay(4u);   /* ADC2 free-running: 8 results take 2.7 ms (ADC2_FREE_RUN_MEAN) */

    /* Re-sample V_in with INPUT_EN now asserted. */
    /* --- Take a fresh V_in reading before mode selection (§5.1) ---
     *
     * adc_measurements.v_in_mv is only updated by adc_monitor_update(), in
     * the TIM7 PID ISR, which does not run while IDLE.
     *
     * With v_in_mv = 0 the mode selector would always choose BOOST (because
     * target_voltage_mv > 0 + MODE_HYSTERESIS_MV), then the first TIM7
     * execution would read the actual V_in, fail the V_in range check for the
     * selected mode (e.g. BOOST: V_in > V_set − BOOST_VIN_MARGIN_MV; future
     * BUCK_BOOST: similar per-mode check), and call enter_fault() before a
     * single useful PID cycle completes — killing the outputs and leaving the
     * debug buffer nearly empty.
     *
     * The synchronized ADC2 ring runs from init (the HRTIM counters run
     * while IDLE), so the last scans, taken in the 2 ms above, give mode
     * selection a valid V_in reading.                                     */
    (void)adc_monitor_update(VOUT_MEDIAN_SAMPLES);

    /* --- No input: stay IDLE (2026-11-09) ---
     * VS_GOOD passed above, but on 2026-11-09 a start 136 ms after boot
     * (the G474 runs from the ST-LINK before the bench supply is up) read
     * V_in 33 mV, ran the soft-start into nothing and latched SW_UVP; the
     * sink then re-attached 254 times against the latched fault.  Here the
     * input path is dropped and the start refused, so the next VBUSOn (the
     * next attach or Hard Reset) tries again.                             */
    uint32_t v_in_mv = (uint32_t)adc_measurements.v_in_mv;
    if (v_in_mv < VIN_START_MIN_MV)
    {
        power_path_disable();
        regulator_start_low_vin_count++;
        regulator_start_low_vin_mv = v_in_mv;
        return;
    }

    /* --- Determine operating mode based on V_in vs setpoint (§5.1) --- */
    regulator_vin_filt_mv  = v_in_mv;
    regulator_battery_vin_start_mv = v_in_mv;   /* SW_VIN_RISE reference (battery load) */
    regulator_commanded_mv = voltage_mv;
    regulator_ovp_ref_mv   = voltage_mv;
    /* Start in buck below the buck-boost band, otherwise in buck-boost, and
     * never in boost (see "Boost starts"): step 3b moves on to boost once
     * V_out is above V_in + BB_ABOVE_VIN_MV.                              */
    vin_range_cycles = 0u;
    regulator_mode = ((uint64_t)voltage_mv * 1000u < (uint64_t)v_in_mv * regulator_bb_down_pm)
                         ? REGULATOR_MODE_BUCK : REGULATOR_MODE_BUCK_BOOST;

    /* --- Reset PID integrator (§8.8) --- */
    pid_reset_integrator(&pid_state);
    regulator_integrator_reset_requested = false;

    /* --- Configure soft-start (§11.2) ---
     * Number of PID cycles in SOFT_START_RAMP_MS:
     *   ramp_steps = SOFT_START_RAMP_MS × PID_EXECUTION_RATE_HZ / 1000
     *   At 20 kHz, 5 ms → 100 steps.                                      */
    uint32_t ramp_steps = (uint32_t)SOFT_START_RAMP_MS *
                          (uint32_t)PID_EXECUTION_RATE_HZ / 1000u;
    if (ramp_steps == 0u) { ramp_steps = 1u; }
    /* The ramp starts at 0.  A residual or primed V_out (run 1's 410 mV in
     * buck, about V_in in boost) sits above the skip band until the ramp
     * reaches it, so the watchdog holds the pulses off meanwhile (armed
     * below, band set by the first PID cycle).                            */
    uint32_t v_out_now_mv = 0u;
    regulator_skip_raw_threshold = (uint16_t)((PULSE_SKIP_ABOVE_MV * ADC_FULL_SCALE_COUNTS) / VD_MON_FULL_SCALE_MV);
    regulator_skip_off_raw       = 0u;
    skip_state_reset_pulsing();
    if (v_out_now_mv > voltage_mv) { v_out_now_mv = voltage_mv; }
    softstart_increment_mv = (voltage_mv - v_out_now_mv) / ramp_steps;
    if (softstart_increment_mv == 0u) { softstart_increment_mv = 1u; }
    softstart_setpoint_mv = v_out_now_mv;
    softstart_active      = true;
    uvp_settle_ticks      = 0u;
    sweep_on              = false;
    trace_run_cycles      = 0u;

    /* CCM starts off (step 5b enters it once the output carries load), and
     * the period follows the mode (regulator_config.h section 6b). */
    regulator_ccm_active = 0u;
    ccm_hold = 0u;
    ccm_dwell = 0u;
    ccm_ocp_count = 0u;
    ccm_blind_left = 0u;
    buck_ccm_reset(&ccm_state, 0.0f, (float)voltage_mv * 1e-3f, 0.0f);
    buck_ccm_reset(&ilim_state, 0.0f, (float)voltage_mv * 1e-3f, 0.0f);
    regulator_ccm_limiting = 0u;
    regulator_i_out_filt_ma = 0;
    regulator_i_in_filt_ma  = 0;
    regulator_ccm_i_avg_ma  = 0;
    ilim_ramp_q = -1;
    regulator_p_in_mw       = 0;
    regulator_p_out_mw      = 0;
    hrtim_set_switching_period(regulator_mode);

    /* --- Apply forced-HIGH to the static leg for the selected mode --- */
    if (regulator_mode == REGULATOR_MODE_BUCK)
    {
        hrtim_apply_buck_mode_static_leg();
    }
    else if (regulator_mode == REGULATOR_MODE_BUCK_BOOST)
    {
        hrtim_apply_buck_boost_legs();
    }
    else
    {
        hrtim_apply_boost_mode_static_leg();
    }

    /* Power path already enabled above; no second call needed. */

    /* VS is up and both fault lines are healthy: clear the stale flags set
     * while INPUT_EN was low and arm the fault IRQ before switching.        */
    hrtim_fault_irq_rearm();
    hrtim_park_sr();
    hrtim_update_now();
    hrtim_restart_counters();
    buck_phase2_on = (regulator_mode == REGULATOR_MODE_BUCK) && regulator_sr_enable;

    /* --- Enable HRTIM switching outputs for the active legs (§5.5) --- */
    HAL_HRTIM_WaveformOutputStart(&hhrtim1, mode_switching_outputs(regulator_mode));

    /* --- Initialise slope compensation and start TIM6 --- */
    adc_monitor_scale_adc1_buffer();
    uint32_t v_out_mv = (uint32_t)adc_measurements.v_out_mv;
    slope_comp_update_step(v_out_mv, v_in_mv,
                            (SlopeCompMode)regulator_mode);
    slope_comp_start(0u);   /* peak starts at 0; ramps up with soft-start */

    /* --- Start the PID timer (TIM7); the pulse-skip watchdog is armed
     * after the state is RUNNING (below).  Never RUNNING without it.      */
    if (HAL_TIM_Base_Start_IT(&htim7) != HAL_OK)
    {
        regulator_start_tim_fail_count++;
        regulator_stop();
        return;
    }

    regulator_state = REGULATOR_STATE_RUNNING;

    /* Arm the pulse-skip watchdog only now: its ISR disarms itself when the
     * state is not RUNNING, and armed earlier a boot sample above the
     * initial 200 mV window got there first on one boot in three: no
     * skipping for the whole run, and an unloaded boost precharge handover
     * pumped V_out to the OVP (2026-09-28 evening).  The PID ISR re-arms it
     * as well if it ever finds it off while RUNNING.                       */
    ADC1->ISR  = ADC_ISR_AWD1;
    ADC1->IER |= ADC_IER_AWD1IE;
}

/* =========================================================================
 * regulator_stop
 * =========================================================================*/

void regulator_stop(void)
{
    /* Leave RUNNING before the outputs go off: the Timer A period ISR
     * re-enables TA1 every period while RUNNING (pulse skipping), and on
     * the bench (2026-09-27, run 19) a stop left TA1 enabled in IDLE because
     * one period fell between the disable and the state change.  A FAULT
     * stays latched: only regulator_clear_fault() re-arms the ADM1270 and
     * releases it.                                                          */
    if (regulator_state != REGULATOR_STATE_FAULT)
    {
        regulator_state = REGULATOR_STATE_IDLE;
    }
    regulator_ccm_ilim_ramp_ma_s = 0u;   /* a ramp is armed per run (step 5d0) */

    /* Dropping INPUT_EN below makes VS_GOOD (FLT1) fall; that is a normal
     * shutdown, not a fault, so disarm the fault IRQ first.                 */
    hrtim_fault_irq_disarm();

    /* Disable all HRTIM switching outputs immediately (§11.3) */
    hrtim_disable_all_outputs();
    uc_leave();   /* unified modulation's program out (preloaded, taken at the next start) */
    ccm_leave(REGULATOR_CCM_EXIT_STOP);
    bench_pwm_restore();

    /* Stop slope compensation and zero DAC */
    slope_comp_stop();

    /* Stop PID timer */
    HAL_TIM_Base_Stop_IT(&htim7);

    /* Disable power path */
    power_path_disable();

    /* Reset soft-start state */
    softstart_active      = false;
    softstart_setpoint_mv = 0u;
    uvp_settle_ticks      = 0u;

    /* Reset PID integrator for clean restart */
    pid_reset_integrator(&pid_state);
}

/* =========================================================================
 * regulator_clear_fault
 * =========================================================================*/

RegulatorClearResult regulator_clear_fault(void)
{
    if (regulator_state != REGULATOR_STATE_FAULT)
    {
        return REGULATOR_CLEAR_NOT_IN_FAULT;
    }

    /* enter_fault() dropped INPUT_EN.  The ADM1270 (latch-off mode) ignores
     * ENABLE until its TIMER_OFF off-time has elapsed, so hold it low for
     * the full cool-down measured from the fault.                          */
    power_path_disable();
    uint32_t elapsed = HAL_GetTick() - regulator_fault_tick_ms;
    if (elapsed < ADM1270_COOLDOWN_MS)
    {
        HAL_Delay(ADM1270_COOLDOWN_MS - elapsed);
    }

    /* ENABLE low → high re-arms the ADM1270.  Bring VS up with the HRTIM
     * outputs and output path still off to prove the input is healthy,
     * then return to the IDLE power-path state (input off).                */
    RegulatorFaultSource failure;
    bool input_ok = input_path_power_up(&failure);
    power_path_disable();

    if (!input_ok)
    {
        regulator_last_fault_source = failure;
        regulator_fault_tick_ms     = HAL_GetTick();
        return (failure == REGULATOR_FAULT_HW_FLT2) ? REGULATOR_CLEAR_INPUT_OVERCURRENT
                                                    : REGULATOR_CLEAR_INPUT_NOT_GOOD;
    }

    /* Clear flags latched while the input was off; the fault IRQ itself is
     * re-armed by regulator_start() once VS is up.                         */
    HRTIM1->sCommonRegs.ICR = HRTIM_ICR_FLT1C | HRTIM_ICR_FLT2C;

    /* enter_fault() stopped TIM6 and TIM7 by register, which leaves their
     * HAL handles BUSY, and HAL_TIM_Base_Start_IT() then refuses: on the
     * bench (2026-11-09) the first start after a clear ran RUNNING with no
     * PID ISR for 20 s.  Stopping them through HAL makes them READY.       */
    slope_comp_stop();
    HAL_TIM_Base_Stop_IT(&htim7);

    /* Reset regulator state */
    pid_reset_integrator(&pid_state);
    regulator_integrator_reset_requested = false;
    regulator_last_fault_source          = REGULATOR_FAULT_NONE;
    consecutive_backstop_count           = 0u;
    regulator_fault                      = false;

    regulator_state = REGULATOR_STATE_IDLE;
    return REGULATOR_CLEAR_OK;
}

/* =========================================================================
 * regulator_debug_poll
 * =========================================================================*/

/** TRACE_ARM: arg = trigger | post << 4 | threshold_10mv << 16.  Resets the
 *  ring; recording starts at the next PID cycle while RUNNING.            */
static uint32_t trace_arm(uint32_t arg)
{
    const uint32_t trigger = arg & 0xFu;
    uint32_t post = (arg >> 4) & 0xFFFu;
    if (trigger > (uint32_t)REGULATOR_TRACE_TRIG_SWEEP)
    {
        return REGULATOR_TRACE_BAD_ARG;
    }
    if (post >= REGULATOR_TRACE_LEN) { post = REGULATOR_TRACE_LEN - 1u; }
    regulator_trace_ctl.state         = REGULATOR_TRACE_IDLE;   /* the ISR stops writing */
    regulator_trace_ctl.trigger       = trigger;
    regulator_trace_ctl.post          = post;
    regulator_trace_ctl.threshold_mv  = ((arg >> 16) & 0xFFFFu) * 10u;
    regulator_trace_ctl.write_index   = 0u;
    regulator_trace_ctl.trigger_index = 0u;
    regulator_trace_ctl.count         = 0u;
    regulator_trace_ctl.remaining     = post;
    regulator_trace_ctl.pulse_us      = 0u;
    regulator_trace_ctl.pulse_cycles  = 0u;
    trace_switch_event = false;
    trace_last_mode    = 0xFFFFFFFFu;
    regulator_trace_ctl.state         = REGULATOR_TRACE_ARMED;
    return REGULATOR_TRACE_OK;
}

/** SWITCH_PULSE (PID ISR context): open the output switch for arg us; TIM4
 *  (one-pulse, 1 us ticks) reconnects it (regulator_switch_pulse_tim4_isr).
 *  A load disconnect then a connect at the present contract, for loop tests.
 *  Q5/Q6 turn off through the 51 kohm gate pull-up (bench/README.md): at
 *  5 V they let go about 1.4 ms after OUTPUT_EN falls, so shorter pulses do
 *  nothing (2026-10-17).  kp follows output_switch_on (step 2), so for that
 *  1.4 ms the loop runs at the open-switch gain with the load still on.  */
static uint32_t switch_pulse(uint32_t us)
{
#if OUTPUT_SWITCH_ENABLED
    /* Battery load: reclosing onto the pack after V_out has moved is a surge
     * of (V_out - V_pack) / R_series. */
    if (BATTERY)                                    { return REGULATOR_TRACE_NO_SWITCH; }
    if (regulator_state != REGULATOR_STATE_RUNNING) { return REGULATOR_TRACE_NOT_RUNNING; }
    if (us < 1u || us > SWITCH_PULSE_MAX_US)        { return REGULATOR_TRACE_BAD_ARG; }
    if (!output_switch_on || switch_pulse_active)
    {
        return REGULATOR_TRACE_SWITCH_BUSY;
    }
    TIM4->CR1 &= ~TIM_CR1_CEN;
    TIM4->CNT  = 0u;
    TIM4->ARR  = us - 1u;          /* update after us ticks (one-pulse) */
    TIM4->SR   = ~TIM_SR_UIF;
    regulator_trace_ctl.pulse_us     = us;
    regulator_trace_ctl.pulse_cycles = 0u;
    switch_pulse_active = true;
    trace_switch_event  = true;
    output_switch_on    = false;
    switch_pulse_t0     = DWT->CYCCNT;
    OUTPUT_EN_WRITE(GPIO_PIN_RESET);
    TIM4->CR1 |= TIM_CR1_CEN;
    return REGULATOR_TRACE_OK;
#else
    (void)us;
    return REGULATOR_TRACE_NO_SWITCH;
#endif
}

/** Stop a SWITCH_PULSE in progress: the power path is going off or being
 *  re-enabled, and TIM4 must not reconnect afterwards.                    */
static void switch_pulse_cancel(void)
{
    TIM4->CR1 &= ~TIM_CR1_CEN;
    TIM4->SR   = ~TIM_SR_UIF;
    switch_pulse_active = false;
}

void regulator_switch_pulse_tim4_isr(void)
{
#if OUTPUT_SWITCH_ENABLED
    if (!switch_pulse_active)
    {
        return;
    }
    /* Reconnect only where step 4c could have; otherwise it is left to
     * step 4c (a start in progress) or to nobody (stopped, faulted).     */
    if (regulator_state == REGULATOR_STATE_RUNNING && !softstart_active && !output_switch_on)
    {
        OUTPUT_EN_WRITE(GPIO_PIN_SET);
        regulator_trace_ctl.pulse_cycles = DWT->CYCCNT - switch_pulse_t0;
        output_switch_on = true;
    }
    switch_pulse_active = false;
#endif
}

#if BATTERY
/**
 * battery_measure_pack — Close the output switch with every FET and the input
 * path off (IDLE), let the pack charge the converter-side ceramics, read it on
 * VD_MON, open the switch again.  Task context (HAL_Delay).
 */
static uint32_t battery_measure_pack(void)
{
    OUTPUT_EN_WRITE(GPIO_PIN_SET);
    HAL_Delay(BATTERY_MEASURE_MS);
    const uint32_t raw = adc_monitor_update(VOUT_MEDIAN_SAMPLES);
    OUTPUT_EN_WRITE(GPIO_PIN_RESET);
    return (raw * VD_MON_FULL_SCALE_MV) / ADC_FULL_SCALE_COUNTS;
}

/**
 * battery_start — START in the battery-load build (regulator_config.h): read
 * the pack, start at its voltage (at least SETPOINT_MIN_MV) with the switch
 * open; step 4c closes it once V_out is there and moves the target to the
 * ceiling.  regulator_ccm_ilim_ma is the current from the first cycle.
 */
static uint32_t battery_start(uint32_t ceiling_mv)
{
    if (ceiling_mv < SETPOINT_MIN_MV || ceiling_mv > BATTERY_CEILING_MAX_MV) { return REGULATOR_SET_OUT_OF_RANGE; }
    if (regulator_state != REGULATOR_STATE_IDLE)                           { return REGULATOR_SET_NOT_IDLE; }
    const uint32_t pack_mv = battery_measure_pack();
    regulator_battery_pack_mv = pack_mv;
    if (pack_mv >= ceiling_mv) { return REGULATOR_SET_PACK_AT_CEILING; }

    regulator_battery_ceiling_mv = ceiling_mv;
    regulator_cl_uvp_mv          = BATTERY_CL_UVP_MV;
    battery_ka_last              = regulator_battery_keepalive;
    battery_ka_cycles            = 0u;
    battery_vin_rise_cycles      = 0u;
    regulator_set_target_voltage((pack_mv > SETPOINT_MIN_MV) ? pack_mv : SETPOINT_MIN_MV);
    regulator_start();
    return (regulator_state == REGULATOR_STATE_RUNNING) ? REGULATOR_SET_OK : REGULATOR_SET_START_FAILED;
}

/** battery_set_ceiling — SET_VOLTAGE in the battery-load build. */
static uint32_t battery_set_ceiling(uint32_t mv)
{
    if (mv < SETPOINT_MIN_MV || mv > BATTERY_CEILING_MAX_MV) { return REGULATOR_SET_OUT_OF_RANGE; }
    regulator_battery_ceiling_mv = mv;
    if (regulator_state == REGULATOR_STATE_RUNNING && output_switch_on)
    {
        regulator_set_target_voltage(mv);
    }
    return REGULATOR_SET_OK;
}
#endif

static void debug_complete(uint32_t cmd, uint32_t result)
{
    regulator_debug.result   = result;
    regulator_debug.last_cmd = cmd;
    regulator_debug.done_count++;
    regulator_debug.request  = REGULATOR_DEBUG_CMD_NONE;
}

/**
 * regulator_debug_poll_isr — Service the mailbox commands that never block
 * (SET_VOLTAGE, STOP) from the PID ISR.  With OUTPUT_EN high the USBPD CAD
 * task (priority 6) holds the CPU and the default task that runs
 * regulator_debug_poll() never gets it (2026-09-28 evening: a set-voltage
 * request sat unserviced for 10 s while regulating).  PC8 is also the
 * TCPP03 ENABLE pin in the USBPD BSP.
 */
static void regulator_debug_poll_isr(void)
{
    uint32_t cmd = regulator_debug.request;
    if (cmd == REGULATOR_DEBUG_CMD_STOP)
    {
        regulator_stop();
        debug_complete(cmd, 0u);
    }
    else if (cmd == REGULATOR_DEBUG_CMD_SNAPSHOT)
    {
        /* Not in CCM: holding Q1 off with Q2 and Q3 on drives the inductor
         * current negative (the marker is a DCM skip). */
        if (regulator_state != REGULATOR_STATE_RUNNING || regulator_ccm_active)
        {
            debug_complete(cmd, 1u);
            return;
        }
        uint32_t scan = adc_monitor_latest_scan();
        for (uint32_t k = 0u; k < ADC1_DMA_SCANS; k++)   /* oldest first */
        {
            scan = (scan + 1u) % ADC1_DMA_SCANS;
            regulator_snapshot_trace[k] = adc_monitor_vd_at(scan);
        }
        HRTIM1->sCommonRegs.ODISR = skip_outputs(regulator_mode);
        snapshot_hold_cycles = SNAPSHOT_HOLD_PID_CYCLES;
        debug_complete(cmd, 0u);
    }
    else if (cmd == REGULATOR_DEBUG_CMD_TRACE_ARM)
    {
        debug_complete(cmd, trace_arm(regulator_debug.arg));
    }
    else if (cmd == REGULATOR_DEBUG_CMD_SWITCH_PULSE)
    {
        debug_complete(cmd, switch_pulse(regulator_debug.arg));
    }
    else if (cmd == REGULATOR_DEBUG_CMD_SET_VOLTAGE)
    {
        uint32_t mv = regulator_debug.arg;
        uint32_t result = REGULATOR_SET_OUT_OF_RANGE;
        if (BATTERY)
        {
#if BATTERY
            result = battery_set_ceiling(mv);
#endif
        }
        else if (PD_OWNS_VBUS)
        {
            result = REGULATOR_SET_PD_OWNS_VBUS;
        }
        else if (mv >= SETPOINT_MIN_MV && mv <= SETPOINT_MAX_MV)
        {
            regulator_set_target_voltage(mv);
            result = REGULATOR_SET_OK;
        }
        debug_complete(cmd, result);
    }
}

void regulator_debug_poll(void)
{
    uint32_t cmd = regulator_debug.request;
    if (cmd == REGULATOR_DEBUG_CMD_NONE)
    {
        return;
    }

    uint32_t result;
    switch (cmd)
    {
        case REGULATOR_DEBUG_CMD_CLEAR_FAULT:
            result = (uint32_t)regulator_clear_fault();
            break;
        case REGULATOR_DEBUG_CMD_STOP:
            regulator_stop();
            result = 0u;
            break;
        case REGULATOR_DEBUG_CMD_BENCH_PWM_ON:
            result = (uint32_t)regulator_bench_pwm(true);
            break;
        case REGULATOR_DEBUG_CMD_BENCH_PWM_OFF:
            result = (uint32_t)regulator_bench_pwm(false);
            break;
        case REGULATOR_DEBUG_CMD_BENCH_CCM_PWM:
            result = (uint32_t)regulator_bench_ccm_pwm(regulator_debug.arg & 0xFFFFu,
                                                       regulator_debug.arg >> 16);
            break;
        case REGULATOR_DEBUG_CMD_TRACE_ARM:
            result = trace_arm(regulator_debug.arg);   /* not RUNNING: the ISR is idle */
            break;
        case REGULATOR_DEBUG_CMD_SWITCH_PULSE:
            if (regulator_state == REGULATOR_STATE_RUNNING)
            {
                return;   /* the PID ISR services it (regulator_debug_poll_isr) */
            }
            result = REGULATOR_TRACE_NOT_RUNNING;
            break;
        case REGULATOR_DEBUG_CMD_SET_VOLTAGE:
        case REGULATOR_DEBUG_CMD_START:
        {
            uint32_t mv = regulator_debug.arg;
            if (BATTERY)
            {
#if BATTERY
                result = (cmd == REGULATOR_DEBUG_CMD_START) ? battery_start(mv) : battery_set_ceiling(mv);
#endif
            }
            else if (PD_OWNS_VBUS)
            {
                result = REGULATOR_SET_PD_OWNS_VBUS;
            }
            else if (mv < SETPOINT_MIN_MV || mv > SETPOINT_MAX_MV)
            {
                result = REGULATOR_SET_OUT_OF_RANGE;
            }
            else if (cmd == REGULATOR_DEBUG_CMD_SET_VOLTAGE)
            {
                regulator_set_target_voltage(mv);
                result = REGULATOR_SET_OK;
            }
            else if (regulator_state != REGULATOR_STATE_IDLE)
            {
                result = REGULATOR_SET_NOT_IDLE;
            }
            else
            {
                regulator_set_target_voltage(mv);
                regulator_start();
                result = (regulator_state == REGULATOR_STATE_RUNNING)
                             ? REGULATOR_SET_OK : REGULATOR_SET_START_FAILED;
            }
            break;
        }
        default:
            result = REGULATOR_DEBUG_RESULT_UNKNOWN_CMD;
            break;
    }

    if (regulator_debug.request == cmd)   /* not already done by the ISR */
    {
        debug_complete(cmd, result);
    }
}

/* =========================================================================
 * regulator_bench_pwm
 * =========================================================================*/

RegulatorBenchResult regulator_bench_pwm(bool on)
{
    if (!on)
    {
        if (regulator_bench_pwm_active)
        {
            hrtim_fault_irq_disarm();
            hrtim_disable_all_outputs();
            bench_pwm_restore();
        }
        return REGULATOR_BENCH_OK;
    }

    if (regulator_bench_pwm_active)
    {
        return REGULATOR_BENCH_OK;
    }
    if (regulator_state != REGULATOR_STATE_IDLE)
    {
        return REGULATOR_BENCH_NOT_IDLE;
    }
    if (HAL_GPIO_ReadPin(PIN_INPUT_EN_PORT, PIN_INPUT_EN_PIN) == GPIO_PIN_SET)
    {
        return REGULATOR_BENCH_INPUT_PATH_ON;
    }
    if (!vs_good() || !is_good())
    {
        return REGULATOR_BENCH_FAULT_LINE_LOW;
    }

    HRTIM_Timerx_TypeDef *ta = &HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_A];
    HRTIM_Timerx_TypeDef *tb = &HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_B];

    /* Buck-mode leg configuration, then drop the comparator event so the
     * waveform depends only on PER/CMP2/CMP3 and the dead-time.            */
    hrtim_apply_buck_mode_static_leg();
    bench_saved_set_rst[0] = ta->SETx1R;
    bench_saved_set_rst[1] = ta->RSTx1R;
    bench_saved_set_rst[2] = tb->SETx1R;
    bench_saved_set_rst[3] = tb->RSTx1R;
    ta->SETx1R &= ~HRTIM_SET1R_EXTVNT4;
    ta->RSTx1R &= ~HRTIM_RST1R_EXTVNT4;
    tb->SETx1R &= ~HRTIM_SET1R_EXTVNT4;
    tb->RSTx1R &= ~HRTIM_RST1R_EXTVNT4;
    /* Bench PWM still uses the dead-time pair on Timer B (TB2 = !TB1) with
     * the pre-2026-10-15 sources: Q3 static, Q4 refresh. */
    tb->SETx1R = HRTIM_OUTPUTSET_TIMCMP3;
    tb->RSTx1R = HRTIM_OUTPUTRESET_TIMPER;
    tb->OUTxR |= HRTIM_OUTR_DTEN;
    hrtim_park_sr();
    hrtim_update_now();
    regulator_bench_pwm_active = true;

    hrtim_fault_irq_rearm();
    HAL_HRTIM_WaveformOutputStart(&hhrtim1, HRTIM_OUTPUT_TA1 | HRTIM_OUTPUT_TA2 |
                                            HRTIM_OUTPUT_TB1 | HRTIM_OUTPUT_TB2);
    return REGULATOR_BENCH_OK;
}

RegulatorBenchResult regulator_bench_ccm_pwm(uint32_t t_on_ns, uint32_t fsw_khz)
{
    if (regulator_bench_pwm_active)
    {
        return REGULATOR_BENCH_NOT_IDLE;   /* stop the running bench PWM first */
    }
    if (regulator_state != REGULATOR_STATE_IDLE)
    {
        return REGULATOR_BENCH_NOT_IDLE;
    }
    if (HAL_GPIO_ReadPin(PIN_INPUT_EN_PORT, PIN_INPUT_EN_PIN) == GPIO_PIN_SET)
    {
        return REGULATOR_BENCH_INPUT_PATH_ON;
    }
    if (!vs_good() || !is_good())
    {
        return REGULATOR_BENCH_FAULT_LINE_LOW;
    }
    if (fsw_khz != 200u && fsw_khz != 400u)
    {
        return REGULATOR_BENCH_BAD_ARG;
    }

    /* The period for the asked frequency (as hrtim_set_switching_period),
     * the buck DCM legs as the base, then the CCM edges on top. */
    const uint32_t per = (fsw_khz == 400u) ? BUCK_PERIOD_COUNTS_400 : HRTIM_PERIOD_COUNTS;
    const uint32_t saved_ticks = sw_period_ticks, saved_ns = sw_period_ns;
    sw_period_ticks = per;
    sw_period_ns    = (per * 1000u) / BUCK_CCM_TICKS_PER_US;
    BuckCcmTimingCfg c;
    ccm_timing_cfg(&c, CCM_KIND_BUCK);
    if (!buck_ccm_cfg_valid(&c))
    {
        sw_period_ticks = saved_ticks;
        sw_period_ns    = saved_ns;
        return REGULATOR_BENCH_BAD_ARG;
    }
    regulator_fsw_khz = (uint16_t)fsw_khz;
    const uint32_t idx[4] = { HRTIM_TIMERINDEX_TIMER_A, HRTIM_TIMERINDEX_TIMER_B,
                              HRTIM_TIMERINDEX_TIMER_C, HRTIM_TIMERINDEX_TIMER_D };
    for (uint32_t k = 0u; k < 4u; k++)
    {
        HRTIM1->sTimerxRegs[idx[k]].PERxR = per;
    }
    hrtim_apply_buck_mode_static_leg();
    BuckCcmTiming t;
    buck_ccm_timing(&c, t_on_ns, &t);
    hrtim_write_ccm_timing(&t);
    regulator_on_time_ns = (uint16_t)t.t_on_ns;
    hrtim_update_now();
    hrtim_restart_counters();
    bench_ccm = true;
    regulator_bench_pwm_active = true;

    hrtim_fault_irq_rearm();
    HAL_HRTIM_WaveformOutputStart(&hhrtim1, HRTIM_OUTPUT_TA1 | HRTIM_OUTPUT_TA2 |
                                            HRTIM_OUTPUT_TB1 | HRTIM_OUTPUT_TB2);
    return REGULATOR_BENCH_OK;
}

/**
 * bench_pwm_restore — Put back the set/reset sources saved by bench PWM, or,
 * after bench CCM PWM, the base period and the buck DCM legs.
 * Register writes only: safe from the fault ISR.  Outputs must already be off.
 */
static void bench_pwm_restore(void)
{
    if (!regulator_bench_pwm_active)
    {
        return;
    }
    if (bench_ccm)
    {
        hrtim_set_switching_period(REGULATOR_MODE_BOOST);   /* the base period */
        hrtim_apply_buck_mode_static_leg();
        hrtim_park_sr();
        hrtim_update_now();
        hrtim_restart_counters();
        bench_ccm = false;
        regulator_bench_pwm_active = false;
        return;
    }
    HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_A].SETx1R = bench_saved_set_rst[0];
    HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_A].RSTx1R = bench_saved_set_rst[1];
    HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_B].SETx1R = bench_saved_set_rst[2];
    HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_B].RSTx1R = bench_saved_set_rst[3];
    HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_B].OUTxR &= ~HRTIM_OUTR_DTEN;
    hrtim_update_now();
    regulator_bench_pwm_active = false;
}

/* =========================================================================
 * regulator_set_target_voltage
 * =========================================================================*/

void regulator_set_target_voltage(uint32_t voltage_mv)
{
    pd_interface_notify_voltage_contract(voltage_mv);
}

/* =========================================================================
 * regulator_get_state / regulator_get_mode
 * =========================================================================*/

RegulatorState regulator_get_state(void)
{
    return regulator_state;
}

RegulatorMode regulator_get_mode(void)
{
    return regulator_mode;
}

/* =========================================================================
 * ISR bodies
 * =========================================================================*/

/**
 * regulator_hrtim_tima_period_isr — HRTIM Timer A period (REP) ISR.
 *
 * Fires at every switching period reset (200 kHz at default settings).
 * Reloads DAC3 CH1 with the PID peak value (§7.6).
 * Counts CMP2 backstop events (§10.4).
 *
 * Priority: NVIC_PRIORITY_HRTIM (1) — below TIM6 (0), above TIM7 (2).
 * No FreeRTOS API calls allowed.
 */
CCM_FUNC void regulator_hrtim_tima_period_isr(void)
{
    /* Unused since 2026-09-28 evening: the Timer A period interrupt is no
     * longer enabled (see "V_out sensing and pulse skipping" at the top).  */
}

/**
 * regulator_adc1_awd_isr — ADC1 analog watchdog 1: V_out crossed the skip
 * band (after AWD_FILTER_SAMPLES consecutive samples).  Toggles the pulse
 * outputs and swings the window to the other edge of the band.
 * Priority: NVIC_PRIORITY_HRTIM (1), above the PID ISR, which also writes
 * the window (inside a critical section).
 */
CCM_FUNC void regulator_adc1_awd_isr(void)
{
    const uint32_t cyc0 = DWT->CYCCNT;
    ADC1->ISR = ADC_ISR_AWD1;
    if (regulator_state != REGULATOR_STATE_RUNNING)
    {
        ADC1->IER &= ~ADC_IER_AWD1IE;
        return;
    }
    /* Unified modulation (step 5u): no skipping, both legs always switch. */
    if (uc_active)
    {
        adc_monitor_awd_window(0u, 0xFFFu);
        return;
    }
    /* No pulse skipping in CCM: turning Q1 off alone would leave Q2 and Q3
     * on and pull the current negative.  In boost and buck-boost the window
     * is [0, regulator_ccm_ov_raw] instead (step 7b): the CCM over-voltage
     * cut (CCM_OV_CUT_*) turns the skip outputs off, Q3's rectifier with
     * them, and the next PID tick leaves CCM into DCM, skipping. */
    if (regulator_ccm_active)
    {
        if (regulator_pulses_skipped != 0u || regulator_ccm_ov_cut_enable == 0u ||
            !ccm_ov_cut_mode(regulator_mode))
        {
            adc_monitor_awd_window(0u, 0xFFFu);   /* cut already, or none here: until the PID tick */
            cyc_record(regulator_cyc_awd, DWT->CYCCNT - cyc0);
            return;
        }
        /* Trimmed mean of the newest n samples, highest and lowest dropped
         * (2026-12-14): n consecutive samples over the line tripped on
         * VD_MON switching noise in 15 V buck-boost CCM (run5: 12 cuts, one
         * at 15.92 V with the sink at <= 14.94 V, each a dip to DCM). */
        uint32_t n = regulator_ccm_ov_cut_samples;
        if (n < 3u) { n = 3u; }
        if (n > 8u) { n = 8u; }
        uint16_t v[8];
        adc_monitor_vd_recent(v, n);
        uint32_t sum = 0u, lo = 0xFFFu, hi = 0u;
        for (uint32_t k = 0u; k < n; k++)
        {
            const uint32_t x = v[k];
            sum += x;
            if (x < lo) { lo = x; }
            if (x > hi) { hi = x; }
        }
        const uint32_t mean = (sum - lo - hi) / (n - 2u);
        if (mean <= regulator_ccm_ov_raw)
        {
            regulator_awd_rejected++;
            const uint32_t cap = regulator_awd_max_rejects;
            if (cap != 0u && ++awd_rejects_tick >= cap)
            {
                ADC1->IER &= ~ADC_IER_AWD1IE;
                regulator_awd_masked++;
            }
            cyc_record(regulator_cyc_awd, DWT->CYCCNT - cyc0);
            return;
        }
        HRTIM1->sCommonRegs.ODISR = skip_outputs(regulator_mode);
        regulator_pulses_skipped  = 1u;
        ccm_ov_cut_pending        = 1u;
        adc_monitor_awd_window(0u, 0xFFFu);   /* the exit's step 7b opens [off, 4095] */
        regulator_ccm_ov_cuts++;
        regulator_ccm_ov_cut_mv = (uint16_t)((mean * VD_MON_FULL_SCALE_MV) / ADC_FULL_SCALE_COUNTS);
        regulator_skip_events++;
        cyc_record(regulator_cyc_awd, DWT->CYCCNT - cyc0);
        return;
    }
    /* Software filter: act only if the last AWD_FILTER_SAMPLES samples are
     * all out of the window; otherwise a later sample re-raises the flag.  */
    {
        uint16_t v[8];
        adc_monitor_vd_recent(v, AWD_FILTER_SAMPLES);
        for (uint32_t k = 0u; k < AWD_FILTER_SAMPLES; k++)
        {
            bool out = regulator_pulses_skipped ? (v[k] < regulator_skip_off_raw)
                                                : (v[k] > regulator_skip_raw_threshold);
            if (!out)
            {
                regulator_awd_rejected++;
                /* Bound the storm (AWD_MAX_REJECTS_PER_TICK): the PID tick re-arms. */
                const uint32_t cap = regulator_awd_max_rejects;
                if (cap != 0u && ++awd_rejects_tick >= cap)
                {
                    ADC1->IER &= ~ADC_IER_AWD1IE;
                    regulator_awd_masked++;
                }
                cyc_record(regulator_cyc_awd, DWT->CYCCNT - cyc0);
                return;
            }
        }
    }
    const uint32_t outs = skip_outputs(regulator_mode);
    if (regulator_pulses_skipped == 0u)
    {
        HRTIM1->sCommonRegs.ODISR = outs;
        regulator_pulses_skipped  = 1u;
        adc_monitor_awd_window(regulator_skip_off_raw, 0xFFFu);
    }
    else
    {
        if (snapshot_hold_cycles == 0u) { HRTIM1->sCommonRegs.OENR = outs; }
        regulator_pulses_skipped = 0u;
        adc_monitor_awd_window(0u, regulator_skip_raw_threshold);
    }
    regulator_skip_events++;
    cyc_record(regulator_cyc_awd, DWT->CYCCNT - cyc0);
}

/**
 * regulator_hrtim_fault_isr — HRTIM fault ISR body.
 *
 * Called from HRTIM1_FLT_IRQHandler when FLT1 or FLT2 asserts.
 * The HRTIM hardware has already forced all outputs to their fault state
 * (INACTIVE = LOW → all FETs off).
 *
 * Priority: NVIC_PRIORITY_HRTIM (1).
 * No FreeRTOS API calls allowed.
 */
void regulator_hrtim_fault_isr(void)
{
    /* Determine fault source from HRTIM interrupt status register */
    uint32_t hrtim_isr = HRTIM1->sCommonRegs.ISR;

    RegulatorFaultSource source = REGULATOR_FAULT_NONE;
    if (hrtim_isr & HRTIM_ISR_FLT1)
    {
        source |= REGULATOR_FAULT_HW_FLT1;
    }
    if (hrtim_isr & HRTIM_ISR_FLT2)
    {
        source |= REGULATOR_FAULT_HW_FLT2;
    }

    /* enter_fault() disarms this IRQ: the fault inputs are level-sensitive,
     * so while a line stays asserted clearing the flag would re-fire this
     * priority-1 ISR forever, starving every lower-priority interrupt.
     * Protection is unaffected: the HRTIM hardware keeps forcing the outputs
     * to their fault state independently of this interrupt.                 */
    enter_fault(source);
}

/**
 * regulator_pid_tim7_isr — PID computation ISR body.
 *
 * Fires at 20 kHz.  Sequence (§8, §10.2, §15.1):
 *   1. Read ADC measurements (V_out, V_in, I_L, etc.)
 *   2. Update PID coefficients from runtime-mutable variables.
 *   3. Check for integrator reset request (large setpoint change).
 *   4. Run soft-start setpoint ramp if active (§11.2).
 *   5. Run PID computation → new DAC peak value.
 *   6. Update slope compensation step (§7.2).
 *   7. Update telemetry (§15.1).
 *   8. Software safety checks (§10.2); enter fault if violated.
 *   9. Update regulator_ready flag.
 *
 * Priority: NVIC_PRIORITY_PID_TIM7 (2).
 * No FreeRTOS API calls allowed.
 */
/** The entry's first-duty guess for `kind` (5b): u such that the law's first duty reproduces V_out from the
 *  reference v_entry_mv, plus the losses this setpoint band last ran with (learned), else the default. */
static float ccm_u0_guess(uint8_t kind, const BuckCcmTimingCfg *c, uint32_t setpoint_mv, uint32_t v_out_mv,
                          float v_entry_mv)
{
    const float v_ref_v = (float)setpoint_mv * 1e-3f;
    const CcmULearned *ul = &ccm_u_learned[ccm_u_band(setpoint_mv)];
    const bool learned = ul->period_ns == c->period_ns && ul->v_ref_v > 0.0f && ul->kind == kind;
    if (kind != CCM_KIND_BUCK)
    {
        /* Boost and band: the law's n is in output volts, so the first duty reproduces V_out with
         * u = V_out - V_ref plus the losses (learned, else CCM_BOOST_U0_MV, or for band
         * CCM_BAND_U0_PERMILLE of V_ref). */
        const float u_def = (kind == CCM_KIND_BAND) ? (float)CCM_BAND_U0_PERMILLE * 1e-3f * v_ref_v
                                                    : (float)CCM_BOOST_U0_MV * 1e-3f;
        const float u_base = learned ? ul->u_v * v_ref_v / ul->v_ref_v : u_def;
        return u_base + ((float)v_out_mv - v_entry_mv) * 1e-3f;
    }
    const float u_base = learned ? ul->u_v * v_ref_v / ul->v_ref_v
                                 : -((float)CCM_U0_PERMILLE * 1e-3f * v_ref_v + (float)CCM_U0_MV * 1e-3f);
    return u_base + ((float)v_out_mv - v_entry_mv) * 1e-3f * (1.0f - buck_ccm_refresh_share(c));
}

/** The kinds in V_out order: buck, band, boost. */
static inline uint8_t ccm_kind_rank(uint8_t k)
{
    return (k == CCM_KIND_BUCK) ? 1u : (k == CCM_KIND_BAND) ? 2u : (k == CCM_KIND_BOOST) ? 3u : 0u;
}

/** A running CCM may go straight from `from` to `to`, `mode` being the mode after the switch.  Upward
 *  (regulator_ccm_kind_switch): buck -> band or boost in buck-boost, band -> boost.  Downward
 *  (regulator_ccm_down): boost -> band in buck-boost, band -> buck in buck.  Always the same switching period
 *  in `mode`, and buck's Timer B at one period (the boost / band writer sets Timer B's period to Timer A's;
 *  buck's sets its own). */
static bool ccm_switch_ok(uint8_t from, uint8_t to, RegulatorMode mode)
{
    if (!regulator_ccm_active) { return false; }
    const bool up   = (from == CCM_KIND_BUCK && (to == CCM_KIND_BAND || to == CCM_KIND_BOOST) &&
                       mode == REGULATOR_MODE_BUCK_BOOST) ||
                      (from == CCM_KIND_BAND && to == CCM_KIND_BOOST && mode == REGULATOR_MODE_BUCK_BOOST);
    const bool down = (from == CCM_KIND_BOOST && to == CCM_KIND_BAND && mode == REGULATOR_MODE_BUCK_BOOST) ||
                      (from == CCM_KIND_BAND && to == CCM_KIND_BUCK && mode == REGULATOR_MODE_BUCK);
    if (up && !regulator_ccm_kind_switch) { return false; }
    if (down && !regulator_ccm_down)      { return false; }
    if (!up && !down)                     { return false; }
    if (from == CCM_KIND_BUCK || to == CCM_KIND_BUCK)
    {
        const uint32_t ivl = regulator_ccm_refresh_interval_ns;
        if (ivl != 0u && ivl != sw_period_ns) { return false; }
    }
    return mode_period_ticks(mode) == sw_period_ticks;
}

/** The reference the CCM law runs on (the limit's v_cmd: under the setpoint while it limits or walks up from
 *  a re-seat), at most `setpoint_mv`. */
static uint32_t ccm_ref_mv(uint32_t setpoint_mv)
{
    const float r = ilim_state.v_cmd_v * 1e3f;
    if (!(r > 0.0f))               { return setpoint_mv; }
    return (r < (float)setpoint_mv) ? (uint32_t)r : setpoint_mv;
}

/** Buck -> buck-boost with CCM staying on (5b, regulator_ccm_kind_switch): the mode only.  No output off, no
 *  counter restart, no DCM legs: CCM keeps all four outputs, and this cycle's band / boost edges (6c, one
 *  preloaded set under the update hold) rewrite every Timer A / B source and compare the legs use.  The
 *  skip watchdog stays open (CCM).  The same period in both modes (ccm_switch_ok). */
static void ccm_mode_in_place(RegulatorMode new_mode, uint32_t v_out_mv, uint32_t voltage_mv)
{
    const uint32_t k = regulator_mode_log_index % 8u;
    regulator_mode_log[k][0] = HAL_GetTick();
    regulator_mode_log[k][1] = (uint32_t)regulator_mode | ((uint32_t)new_mode << 8) | (1u << 16);   /* 1: in CCM */
    regulator_mode_log[k][2] = voltage_mv;
    regulator_mode_log[k][3] = regulator_vin_filt_mv;
    regulator_mode_log[k][4] = v_out_mv;
    regulator_mode_log_index++;
    regulator_mode = new_mode;
}

/** Step 10b, the regulator trace (regulator.h, mailbox TRACE_ARM); u_mv is the
 *  signed current command in unified modulation and buck CCM peak current mode. */
static inline __attribute__((always_inline)) void trace_record(uint32_t v_out_mv)
{
    if (trace_run_cycles != 0xFFFFFFFFu) { trace_run_cycles++; }
    if (regulator_trace_ctl.state == REGULATOR_TRACE_ARMED ||
        regulator_trace_ctl.state == REGULATOR_TRACE_TRIGGERED)
    {
        volatile RegulatorTraceCtl *tc = &regulator_trace_ctl;
        bool fire = false;
        if (tc->state == REGULATOR_TRACE_ARMED)
        {
            int32_t err = regulator_pid_error_mv;
            switch (tc->trigger)
            {
                case REGULATOR_TRACE_TRIG_NOW:     fire = true;                     break;
                case REGULATOR_TRACE_TRIG_SWITCH:  fire = trace_switch_event;       break;
                case REGULATOR_TRACE_TRIG_CEILING: fire = trace_at_limit;           break;
                case REGULATOR_TRACE_TRIG_ERROR:
                    fire = (uint32_t)(err < 0 ? -err : err) > tc->threshold_mv;      break;
                case REGULATOR_TRACE_TRIG_CCM:     fire = regulator_ccm_active;     break;
                case REGULATOR_TRACE_TRIG_AFTER:
                    fire = trace_run_cycles >= tc->threshold_mv * (PID_EXECUTION_RATE_HZ / 1000u); break;
                case REGULATOR_TRACE_TRIG_SWEEP:   fire = trace_sweep_turn;         break;
                case REGULATOR_TRACE_TRIG_MODE:
                    fire = trace_last_mode != 0xFFFFFFFFu && (uint32_t)regulator_mode != trace_last_mode;
                    trace_last_mode = (uint32_t)regulator_mode;                  break;
                default: break;
            }
        }
        const float ic = regulator_i_cmd_ma, im = regulator_i_max_ma;
        uint16_t flags = (uint16_t)((uint32_t)regulator_mode & REGULATOR_TRACE_FLAG_MODE_MASK);
        if (regulator_pulses_skipped)    { flags |= REGULATOR_TRACE_FLAG_SKIPPING; }
        if (output_switch_on)            { flags |= REGULATOR_TRACE_FLAG_SWITCH_ON; }
        if (regulator_sr_blend != 0u)    { flags |= REGULATOR_TRACE_FLAG_RECTIFIER; }
        if (trace_at_limit)              { flags |= REGULATOR_TRACE_FLAG_AT_LIMIT; }
        if (switch_pulse_active)         { flags |= REGULATOR_TRACE_FLAG_PULSE_OPEN; }
        if (regulator_ccm_active)        { flags |= REGULATOR_TRACE_FLAG_CCM; }
        if (ilim_state.limiting)         { flags |= REGULATOR_TRACE_FLAG_ILIM; }
        if (fire)                        { flags |= REGULATOR_TRACE_FLAG_TRIGGER; }
        const uint32_t w = tc->write_index;
        regulator_trace[w].v_out_mv = (uint16_t)(v_out_mv > 65535u ? 65535u : v_out_mv);
        regulator_trace[w].i_cmd_ma = (uint16_t)(ic <= 0.0f ? 0.0f : (ic >= 65535.0f ? 65535.0f : ic));
        regulator_trace[w].i_max_ma = (uint16_t)(im <= 0.0f ? 0.0f : (im >= 65535.0f ? 65535.0f : im));
        regulator_trace[w].t_on_ns  = regulator_on_time_ns;
        regulator_trace[w].flags    = flags;
        {
            /* in buck CCM peak current mode: u_mv is the signed command [mA] and i_max_ma COMP1's threshold */
            const float vc = ilim_state.v_cmd_v * 1e3f,
                        u = (regulator_pcmc_ccm_active || uc_active) ? ic : ccm_state.u_v * 1e3f;
            if (regulator_pcmc_ccm_active)
            {
                const float th = regulator_pcmc_ccm_ithr_ma;
                regulator_trace[w].i_max_ma = (uint16_t)(th <= 0.0f ? 0.0f : (th >= 65535.0f ? 65535.0f : th));
            }
            regulator_trace[w].v_cmd_mv = (uint16_t)(vc <= 0.0f ? 0.0f : (vc >= 65535.0f ? 65535.0f : vc));
            regulator_trace[w].u_mv     = (int16_t)(u <= -32767.0f ? -32767.0f : (u >= 32767.0f ? 32767.0f : u));
        }
        tc->write_index = (w + 1u) % REGULATOR_TRACE_LEN;
        tc->count++;
        if (fire)
        {
            tc->trigger_index = w;
            tc->state = (tc->remaining == 0u) ? REGULATOR_TRACE_DONE : REGULATOR_TRACE_TRIGGERED;
        }
        else if (tc->state == REGULATOR_TRACE_TRIGGERED && --tc->remaining == 0u)
        {
            tc->state = REGULATOR_TRACE_DONE;
        }
        trace_switch_event = false;
    }
}

/* =========================================================================
 * Unified modulation (step 5u; unified_control.h)
 * =========================================================================*/

/** The output's current for the loop's seed: ID_MON with its trim [mA]. */
static int32_t unified_i_out_ma(void)
{
    return ((int32_t)adc_measurements.i_out_ma * regulator_id_gain_permille) / 1000 + regulator_id_offset_ma;
}

/** Back to DCM in the mode the voltages call for. */
static void unified_exit(uint32_t v_out_mv, uint32_t commanded_mv)
{
    uc_leave();
    const int32_t i = unified_i_out_ma();
    pid_state.integrator     = (i > 0) ? (float)i : 0.0f;
    pid_state.previous_error = 0.0f;
    change_mode_while_running(regulator_mode, v_out_mv, commanded_mv);
}

/** The synchronized ADC scan in the two longest quiet intervals. */
static uint32_t unified_adc_trigger(const UcEdges *e, uint32_t per)
{
    uint32_t a = 0u, b = 1u;
    for (uint32_t k = 0u; k < 4u; k++)
    {
        const uint32_t len = e->iv_e[k] - e->iv_s[k];
        if (len > e->iv_e[a] - e->iv_s[a]) { b = a; a = k; }
        else if (k != a && (b == a || len > e->iv_e[b] - e->iv_s[b])) { b = k; }
    }
    return adc_sync_place(per, e->iv_s[a], e->iv_e[a], e->iv_s[b], e->iv_e[b]);
}

/**
 * One PID cycle in unified modulation, or false to run the DCM / CCM path.
 * Enters with the output connected and DCM running (not CCM: its exit has
 * its own handover), leaves on uc_enable 0 or V_out under 2.5 V.
 */
static bool unified_cycle(uint32_t v_in_mv, uint32_t v_out_mv, uint32_t commanded_mv,
                          uint32_t effective_setpoint_mv, float v_cmd_mv)
{
    if (uc_active && (!uc_enable || v_out_mv < 2500u || softstart_active))
    {
        unified_exit(v_out_mv, commanded_mv);
        return false;
    }
    const bool entering = !uc_active;
    if (entering && !(uc_enable && output_switch_on && !softstart_active && !regulator_ccm_active &&
                      !ccm_entry_pending && v_out_mv >= 3000u && v_in_mv >= 4500u))
    {
        return false;
    }
    const uint32_t per = sw_period_ticks;
    const float t_s = (float)sw_period_ns * 1e-9f;
    if (entering)
    {
        const int32_t i0 = unified_i_out_ma();
        pid_state.integrator     = (i0 > (int32_t)uc_i_fwd_max_ma) ? (float)uc_i_fwd_max_ma : (i0 > 0 ? (float)i0 : 0.0f);
        pid_state.previous_error = 0.0f;
        uc_valley_est_a = 0.0f;   /* from DCM: L1 at 0 A at the period start */
    }
    /* Its own crossover on the capacitance actually there (the plant is the charge into C) */
    {
        const float w_c = 6.2831853f * uc_loop_fc_hz;
        pid_config.kp = w_c * uc_c_out_uf * 1e-6f;
        pid_config.ki = pid_config.kp * w_c * 0.25f;
        pid_config.kd = 0.0f;
    }
    pid_config.output_min = -(float)uc_i_rev_max_ma;
    pid_config.output_max =  (float)uc_i_fwd_max_ma;
    float i_cmd_ma = pid_update(&pid_state, &pid_config, v_cmd_mv, (float)v_out_mv);
    if (uc_i_open_ma != 0) { i_cmd_ma = (float)uc_i_open_ma; }
    regulator_i_cmd_ma = i_cmd_ma;

    UcEdges e;
    static UcEdges last;
    if (!entering) { uc_anchor_poll(&last); }
    if (!uc_plan((float)v_in_mv * 1e-3f, (float)v_out_mv * 1e-3f, i_cmd_ma * 1e-3f, per, t_s,
                 1.0f / (float)PID_EXECUTION_RATE_HZ, &e))
    {
        if (!entering) { unified_exit(v_out_mv, commanded_mv); }
        return false;
    }
    HRTIM1->sCommonRegs.CR1 |= HRTIM_TIMER_ABCD_UDIS;
    if (entering)
    {
        hrtim_disable_all_outputs();
        hrtim_park_sr();   /* Timer C and D compares off; uc_enter writes D CMP3 */
        uc_enter(&e);
    }
    else
    {
        uc_write(&e);
    }
    HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_C].CMP4xR = unified_adc_trigger(&e, per);
    last = e;
    HRTIM1->sCommonRegs.CR1 &= ~HRTIM_TIMER_ABCD_UDIS;
    /* COMP1: the anchor's threshold, or the peak limit (unified_control.h) */
    const uint32_t protect = IL_MA_TO_DAC_COUNTS((uint32_t)(e.thr_a * 1e3f));
    slope_comp_set_ramp(protect, 0u);
    if (entering)
    {
        __disable_irq();
        regulator_pulses_skipped = 0u;
        adc_monitor_awd_window(0u, 0xFFFu);
        __enable_irq();
        hrtim_update_now();
        hrtim_restart_counters();
        hrtim_wait_timer_a_update();
        HRTIM1->sCommonRegs.OENR = HRTIM_OUTPUT_TA1 | HRTIM_OUTPUT_TA2 | HRTIM_OUTPUT_TB1 | HRTIM_OUTPUT_TB2;
    }
    uc_ticks++;

    regulator_pid_output_dac_counts = (uint16_t)protect;
    regulator_pid_error_mv = (int32_t)effective_setpoint_mv - (int32_t)v_out_mv;
    if (!software_safety_checks_pass(v_out_mv, v_in_mv, commanded_mv, regulator_ovp_ref_mv, regulator_mode))
    {
        return true;   /* fault entered (uc_leave there) */
    }
    if (effective_setpoint_mv > 0u)
    {
        const int32_t tol = (int32_t)(effective_setpoint_mv / 50u);
        regulator_ready = regulator_pid_error_mv >= -tol && regulator_pid_error_mv <= tol;
    }
    DebugSample s;
    s.v_out_mv      = v_out_mv;
    s.v_in_mv       = adc_measurements.v_in_mv;
    s.i_inductor_ma = (uint32_t)adc_measurements.i_inductor_ma;
    s.i_out_ma      = (uint32_t)adc_measurements.i_out_ma;
    s.dac_counts    = (uint16_t)protect;
    s.error_mv      = regulator_pid_error_mv;
    s.state         = (uint8_t)regulator_state;
    s.mode          = (uint8_t)regulator_mode;
    debug_log_record(&s);
    trace_record(v_out_mv);
    return true;
}

CCM_FUNC void regulator_pid_tim7_isr(void)
{
    if (regulator_state != REGULATOR_STATE_RUNNING)
    {
        return;
    }

    const uint32_t cyc0 = DWT->CYCCNT;
    PCP_BEGIN(cyc0);
    {   /* bench: ADC1 results per PID period (DMA ring advance), last 16 */
        static uint32_t prev_next = 0u;
        uint32_t next = ADC1_DMA_BUFFER_LENGTH - hadc1.DMA_Handle->Instance->CNDTR;
        regulator_adc_per_pid[regulator_adc_per_pid_idx++ & 15u] =
            (uint8_t)((next + ADC1_DMA_BUFFER_LENGTH - prev_next) % ADC1_DMA_BUFFER_LENGTH);
        prev_next = next;
    }
    if (snapshot_hold_cycles != 0u && --snapshot_hold_cycles == 0u &&
        regulator_pulses_skipped == 0u)
    {
        HRTIM1->sCommonRegs.OENR = skip_outputs(regulator_mode);   /* marker over */
    }
    regulator_debug_poll_isr();
    PCP(1);
    if (regulator_state != REGULATOR_STATE_RUNNING)
    {
        return;   /* a STOP from the mailbox */
    }
#if BATTERY
    /* No PD stack times anything out: the host's keepalive does. */
    if (regulator_battery_keepalive != battery_ka_last)
    {
        battery_ka_last   = regulator_battery_keepalive;
        battery_ka_cycles = 0u;
    }
    else if (++battery_ka_cycles >= BATTERY_KEEPALIVE_MS * (PID_EXECUTION_RATE_HZ / 1000u))
    {
        regulator_battery_keepalive_stops++;
        regulator_stop();   /* switch open, every FET off */
        return;
    }
    /* No rectifier windows: DCM through the body diodes cannot reverse. */
    regulator_sr_enable = 0u;
#endif
    awd_rejects_tick = 0u;   /* AWD_MAX_REJECTS_PER_TICK: a new budget each period */
    if ((ADC1->IER & ADC_IER_AWD1IE) == 0u)
    {
        ADC1->IER |= ADC_IER_AWD1IE;   /* see regulator_start; also re-arms after the reject cap */
    }

    /* --- 1. ADC conversions (adc_monitor.h, timer-synchronized scans) ---
     * V_out as the trimmed mean of the last VOUT_MEDIAN_SAMPLES VD_MON
     * samples, one per switching period (see "V_out sensing and pulse
     * skipping"): the PID, soft-start, OVP/UVP and the debug log all see it.
     * The newest raw sample is in adc_measurements.v_out_mv.  V_in is the
     * trimmed mean of the last ADC_SYNC_AVG_SCANS VS_MON samples, taken at
     * the same instants.                                                  */
    const uint32_t cyc_poll = DWT->CYCCNT;
    regulator_vout_est_raw = adc_monitor_update(VOUT_MEDIAN_SAMPLES);   /* also V_in and the currents */
    cyc_record(regulator_cyc_vin_poll, DWT->CYCCNT - cyc_poll);
    PCP(2);
    uint32_t v_in_mv = adc_measurements.v_in_mv;
    uint32_t v_out_mv  = ((uint32_t)regulator_vout_est_raw
                          * VD_MON_FULL_SCALE_MV) / ADC_FULL_SCALE_COUNTS;
    uint32_t i_l_ma    = adc_measurements.i_inductor_ma;
    (void)i_l_ma;   /* telemetry only */

    /* TODO(debug): If v_out_mv or v_in_mv reads zero, check ADC1/ADC2 DMA
     * init in stm32g4xx_hal_msp.c and confirm INPUT_EN is asserted before
     * regulator_start() powers the voltage-divider network (§5.1). */

    /* --- 2. Loop gains from the capacitance on the output (regulator_config.h,
     * LOOP_CROSSOVER_HZ): kp = 2 pi fc C [mA/mV], PI zero at fc / 4.  The
     * VBUS side counts once the output switch is on (step 4c).            */
    {
        const float c_uf = regulator_c_int_uf + (output_switch_on ? regulator_c_ext_uf : 0.0f);
        /* Peak current mode from the start (PCMC_CCM_ONLY): the soft-start's crossover until the switch closes
         * (C_int only; with C_ext's 250 uF counted, 300 Hz limit-cycled into the resistor, bench 2026-11-22) */
        const float fc   = (regulator_pcmc_ccm >= PCMC_CCM_ONLY && regulator_ccm_active && !output_switch_on &&
                            regulator_pcmc_loop_fc_hz > 0.0f) ? regulator_pcmc_loop_fc_hz : regulator_loop_fc_hz;
        const float w_c  = 6.2831853f * fc;
        pid_kp = w_c * c_uf * 1e-6f;
        pid_ki = pid_kp * w_c * 0.25f;
        pid_config.kp = pid_kp;
        pid_config.ki = pid_ki;
        pid_config.kd = 0.0f;
    }

    /* V_in low-pass for mode selection (VIN_FILTER_SHIFT). */
    {
        int32_t d = (int32_t)v_in_mv - (int32_t)regulator_vin_filt_mv;
        regulator_vin_filt_mv = (uint32_t)((int32_t)regulator_vin_filt_mv +
                                           (d / (1 << VIN_FILTER_SHIFT)));
    }

    /* --- 3. Integrator reset request (§8.8) ---
     * The setpoint is slewed (step 4a), so a new target never steps the
     * loop, and resetting the integrator mid-regulation would drop the
     * output; the request is only acknowledged.  A mode change still
     * resets it (change_mode_while_running).                              */
    regulator_integrator_reset_requested = false;

    /* --- 4-. Bench sweep of the target (regulator_sweep_*) --- */
    trace_sweep_turn = false;
    {
        uint32_t lo = regulator_sweep_lo_mv, hi = regulator_sweep_hi_mv;
        const uint32_t rate = regulator_sweep_rate_mv_s;
#if BATTERY
        if (hi > regulator_battery_ceiling_mv) { hi = regulator_battery_ceiling_mv; }
#endif
        const bool ready = output_switch_on || (regulator_output_hold_open && !softstart_active);
        if (rate == 0u || lo < SETPOINT_MIN_MV || hi <= lo || !ready) { sweep_on = false; }
        else
        {
            if (!sweep_on)
            {
                uint32_t c = regulator_commanded_mv;
                if (c < lo) { c = lo; }
                if (c > hi) { c = hi; }
                sweep_uv = c * 1000u;
                sweep_up = (c < hi);
                sweep_on = true;
            }
            const uint32_t step_uv = (rate * 1000u) / PID_EXECUTION_RATE_HZ;
            if (sweep_up)
            {
                sweep_uv += step_uv;
                if (sweep_uv >= hi * 1000u) { sweep_uv = hi * 1000u; sweep_up = false; regulator_sweep_turns++; trace_sweep_turn = true; }
            }
            else
            {
                sweep_uv = (sweep_uv > lo * 1000u + step_uv) ? sweep_uv - step_uv : lo * 1000u;
                if (sweep_uv <= lo * 1000u) { sweep_up = true; regulator_sweep_turns++; trace_sweep_turn = true; }
            }
            regulator_sweep_mv = sweep_uv / 1000u;
            target_voltage_mv  = regulator_sweep_mv;
        }
    }

    PCP(3);
    /* --- 4a. Setpoint slew and the relative-OVP reference ---
     * Rising, the OVP reference follows the setpoint.  Falling, V_out trails
     * the setpoint by as much as the load allows (DCM, no reverse flow), so
     * the reference holds the level the transition started from until the
     * setpoint is at the target and V_out is back within
     * OVP_HOLD_RELEASE_PCT of it (regulator_config.h).  A real overshoot
     * above the old level still trips.                                     */
    {
        uint32_t tgt = target_voltage_mv;
        uint32_t cmd = regulator_commanded_mv;
        if (tgt < cmd && regulator_ovp_ref_mv < cmd) { regulator_ovp_ref_mv = cmd; }
        if (cmd + SETPOINT_SLEW_UP_MV_PER_CYCLE < tgt)        { cmd += SETPOINT_SLEW_UP_MV_PER_CYCLE; }
        else if (cmd > tgt + SETPOINT_SLEW_DOWN_MV_PER_CYCLE) { cmd -= SETPOINT_SLEW_DOWN_MV_PER_CYCLE; }
        else                                                  { cmd = tgt; }
        regulator_commanded_mv = cmd;
        if (regulator_ovp_ref_mv < cmd ||
            (cmd == tgt && v_out_mv * 100u <= cmd * (100u + OVP_HOLD_RELEASE_PCT)))
        {
            regulator_ovp_ref_mv = cmd;
        }
    }
    const uint32_t commanded_mv = regulator_commanded_mv;

    bool ccm_mode_switch = false;   /* 3b -> 5b: buck CCM reached buck-boost, or band CCM reached buck */
    bool ccm_buck_legs   = false;   /* 5b -> 6c: band -> buck, buck's Timer A / B sources back first */
    /* --- 3b. Mode selection (§5.1), every cycle: where the slewed setpoint
     * is headed, gated by where V_out is (determine_mode_from_voltages).
     * The loop's current command carries over unchanged (step 5).       */
    {
        /* Buck CCM with the kind switch on: buck -> buck-boost when the law's own reference (the limit's
         * v_cmd, ccm_ref_mv) gets there, not the ramp's setpoint ahead of it.  The limit's re-seat at an
         * entry left the reference about 1 V behind an 80 V/s ramp, and the change landed band CCM under
         * the reference it can make (bench 2026-11-14: auto at 22.0 V, forced at 22.97 V; threshold 23 V). */
        uint32_t mode_mv = commanded_mv;
        if (regulator_ccm_active && regulator_ccm_kind_switch && regulator_ccm_kind == CCM_KIND_BUCK)
        {
            const uint32_t ref_mv = ccm_ref_mv(commanded_mv);
            if (ref_mv < mode_mv) { mode_mv = ref_mv; }
        }
        RegulatorMode new_mode = determine_mode_from_voltages(regulator_vin_filt_mv,
                                                              mode_mv, v_out_mv);
        if (ccm_mode_settle != 0u) { ccm_mode_settle--; }
        /* Boost-kind CCM drives the same legs in buck-boost and boost mode
         * (Q1 held on with its refresh, Q4 / Q3 switching), so buck-boost to
         * boost need not leave it; the change runs when CCM ends.  2026-11-12,
         * 8S pack at 31 V from 24.5 V: CCM's own current lifted V_out over
         * V_in + BB_ABOVE_VIN_MV through the pack's resistance, the MODE exit
         * dropped it to the buck-boost DCM cap (about 1.1 A), V_out fell back
         * under the edge inside CCM_MODE_SETTLE, and CCM re-entered after
         * CCM_REENTRY_HOLD: a 1 kHz cycle, 0.2 ms CCM / 1 ms DCM at 10 A
         * peaks, about 1.1 A whatever the limit, Q1 hot (exit log: MODE). */
        const bool ccm_keeps_mode = regulator_ccm_active && regulator_ccm_kind == CCM_KIND_BOOST &&
                                    regulator_mode == REGULATOR_MODE_BUCK_BOOST &&
                                    new_mode == REGULATOR_MODE_BOOST;
        if (new_mode != regulator_mode && !ccm_keeps_mode && !uc_active)   /* unified: one law for all */
        {
            /* Out of CCM first (5b), then CCM_MODE_SETTLE cycles in DCM.  Buck CCM into
             * buck-boost: 5b may instead switch straight to band or boost CCM
             * (regulator_ccm_kind_switch), else it exits as before. */
            const bool ccm_up_bb   = regulator_ccm_kind_switch && regulator_ccm_kind == CCM_KIND_BUCK &&
                                     new_mode == REGULATOR_MODE_BUCK_BOOST;
            const bool ccm_down_bk = regulator_ccm_down && regulator_ccm_kind == CCM_KIND_BAND &&
                                     new_mode == REGULATOR_MODE_BUCK;
            /* Boost CCM from boost into buck-boost (regulator_ccm_down): the same legs, so only the mode. */
            const bool ccm_down_bb = regulator_ccm_down && regulator_ccm_kind == CCM_KIND_BOOST &&
                                     regulator_mode == REGULATOR_MODE_BOOST && new_mode == REGULATOR_MODE_BUCK_BOOST &&
                                     mode_period_ticks(new_mode) == sw_period_ticks;
            if (regulator_ccm_active && ccm_exit_request == REGULATOR_CCM_EXIT_NONE && ccm_down_bb)
            {
                ccm_mode_in_place(new_mode, v_out_mv, commanded_mv);
            }
            else if (regulator_ccm_active && ccm_exit_request == REGULATOR_CCM_EXIT_NONE && (ccm_up_bb || ccm_down_bk))
            {
                ccm_mode_switch = true;   /* 5b: switch in place, or exit */
            }
            else if (regulator_ccm_active)  { ccm_exit_request = REGULATOR_CCM_EXIT_MODE; }
            else if (ccm_mode_settle == 0u) { change_mode_while_running(new_mode, v_out_mv, commanded_mv); }
        }
    }

    PCP(4);
    /* --- 4. Soft-start setpoint ramp (§11.2) --- */
    uint32_t effective_setpoint_mv;
    if (softstart_active)
    {
        softstart_setpoint_mv += softstart_increment_mv;
        if (softstart_setpoint_mv >= commanded_mv)
        {
            softstart_setpoint_mv = commanded_mv;
            softstart_active      = false;
            /* V_out lags the ramp (from 11.8 V in, 2.5 V at the ramp's end, still
             * rising, and SW_UVP, 2026-12-13): the UVP waits for it to arrive. */
            uvp_settle_ticks = (uint16_t)((SOFT_START_SETTLE_MS * PID_EXECUTION_RATE_HZ) / 1000u);
            regulator_start_settle_ticks = 0u;
        }
        effective_setpoint_mv = softstart_setpoint_mv;
    }
    else
    {
        effective_setpoint_mv = commanded_mv;
    }
    if (!softstart_active && uvp_settle_ticks != 0u)
    {
        if (v_out_mv * 100u >= commanded_mv * SOFT_START_SETTLE_PCT)
        {
            if (regulator_start_settle_ticks != 0u) { regulator_start_settle_late++; }
            uvp_settle_ticks = 0u;
        }
        else
        {
            uvp_settle_ticks--;
            regulator_start_settle_ticks = (uvp_settle_ticks == 0u) ? 0xFFFFu
                                                                     : (uint16_t)(regulator_start_settle_ticks + 1u);
        }
    }

    /* --- 4c. Connect the output (see OUTPUT_CONNECT_MARGIN_MV) ---
     * After soft-start, with V_out near the target.                       */
#if OUTPUT_SWITCH_ENABLED
    if (!output_switch_on && !softstart_active && !switch_pulse_active && !regulator_output_hold_open &&
        v_out_mv + OUTPUT_CONNECT_MARGIN_MV >= commanded_mv)
    {
        OUTPUT_EN_WRITE(GPIO_PIN_SET);
        output_switch_on = true;
#if BATTERY
        /* On the pack now: up to the ceiling, the current limit holding it
         * at V_pack + I R on the way. */
        regulator_set_target_voltage(regulator_battery_ceiling_mv);
#endif
    }
#endif

    /* --- 5. Voltage loop: average output-current command ---
     * The PID's output is the average current into the output node, I_cmd
     * [mA] (2026-10-12).  Step 6 turns it into this mode's DCM peak current
     * and on-time, so the plant the loop sees is C dV/dt = I_cmd - I_load
     * in every mode and at every V_in: a mode change, or V_in moving during
     * a ramp, leaves the command where it was.  Its ceiling is what the mode
     * can deliver at this operating point, so the integrator cannot wind
     * past it.
     *
     * Inductor charging and discharging voltages per mode (both legs DCM,
     * see HRTIM_BOOST_SWITCHING_OUTPUTS; Vd a body-diode drop):
     *   buck        charge V_in - V_out, discharge V_out + Vd (Q2)
     *   boost       charge V_in,         discharge V_out - V_in + Vd (Q3)
     *   buck-boost  charge V_in,         discharge V_out + 2 Vd (Q2, Q3)
     * A pulse to peak current I delivers Q = L I^2 k / 2 to the output, with
     * k = 1/charge + 1/discharge in buck (the output takes the current while
     * L charges and while it discharges) and k = 1/discharge in boost and
     * buck-boost (only while it discharges).                               */
    /* With the rectifier on (regulator_sr_enable) the freewheel path has no
     * diode drop for most of the discharge: the model leaves it out. */
    if (!regulator_sr_enable)                      { regulator_sr_blend = 0u; }
    else if (regulator_sr_blend < SR_BLEND_FULL)   { regulator_sr_blend++; }
    const uint32_t blend = regulator_sr_blend;
    const uint32_t vd_mv = (DCM_DIODE_DROP_MV * (SR_BLEND_FULL - blend)) / SR_BLEND_FULL;
    uint32_t chg_mv, dis_mv;
    if (regulator_mode == REGULATOR_MODE_BUCK)
    {
        chg_mv = (v_in_mv > v_out_mv + 1000u) ? (v_in_mv - v_out_mv) : 1000u;
        dis_mv = v_out_mv + vd_mv;
    }
    else if (regulator_mode == REGULATOR_MODE_BOOST)
    {
        chg_mv = v_in_mv;
        dis_mv = ((v_out_mv > v_in_mv) ? (v_out_mv - v_in_mv) : 0u) + vd_mv;
    }
    else
    {
        chg_mv = v_in_mv;
        dis_mv = v_out_mv + 2u * vd_mv;
    }
    if (chg_mv < 1000u) { chg_mv = 1000u; }
    if (dis_mv < 500u)  { dis_mv = 500u; }
    const float chg_v   = (float)chg_mv * 1e-3f;
    const float dis_v   = (float)dis_mv * 1e-3f;
    const float k_per_v = (regulator_mode == REGULATOR_MODE_BUCK) ? (1.0f / chg_v + 1.0f / dis_v)
                                                                  : (1.0f / dis_v);
    const float l_h     = (float)INDUCTOR_VALUE_NH * 1e-9f;
    const float t_sw_s  = (float)sw_period_ns * 1e-9f;

    /* Longest pulse: the current must reach zero inside the window after
     * the pulse start, t_on + t_off <= window, so
     * t_on <= window * discharge / (charge + discharge); and at most
     * DCM_ON_TIME_CEIL_NS.  With the mode's peak limit that sets the ceiling. */
    const uint32_t window_ns = sw_period_ns
                               - (BOOTSTRAP_REFRESH_NS + DCM_REFRESH_DEADTIME_NS)
                               - DCM_WINDOW_MARGIN_NS;
    uint32_t t_lim_ns = (window_ns * dis_mv) / (chg_mv + dis_mv);   /* < 5000 * 70000 */
    if (t_lim_ns > DCM_ON_TIME_CEIL_NS) { t_lim_ns = DCM_ON_TIME_CEIL_NS; }
    const float peak_max_a = (float)((regulator_mode == REGULATOR_MODE_BUCK_BOOST) ? DCM_MAX_PEAK_MA_BB
                                     : (regulator_mode == REGULATOR_MODE_BOOST)    ? DCM_MAX_PEAK_MA_BOOST
                                                                                   : DCM_MAX_PEAK_MA) * 1e-3f;
    float i_pk_lim_a = (float)t_lim_ns * 1e-9f * chg_v / l_h;
    if (i_pk_lim_a > peak_max_a) { i_pk_lim_a = peak_max_a; }
    const float i_max_ma = 1e3f * 0.5f * l_h * i_pk_lim_a * i_pk_lim_a * k_per_v / t_sw_s;

    PCP(5);
    /* --- 5a. Currents and power (POWER_FILTER_SHIFT): ID_MON, IS_MON and
     * the products with V_out and V_in for the efficiency the bench reads,
     * and IL_MON.  Each is a mean over the switching period (adc_monitor.c).
     * CCM's current (regulator_ccm_ilim_src, ID_MON by default): per cycle
     * for the limit, filtered (regulator_ccm_i_avg_ma) for the light-load
     * exit, SW_OCP and the DCM loop's restart.  IL_MON's INA281 reads 0 for
     * negative current, so in CCM its mean is corrected for the clipped part
     * of the triangle (buck_ccm_unclip_a) with the ripple of the last
     * on-time; on the bench (2026-10-21) it still read 0.35-0.84x at
     * 0.2-0.8 A, and ID_MON 1.05x + 24 mA, so ID_MON is the default. --- */
    {
        const int32_t i_out = (int32_t)adc_measurements.i_out_ma;
        const int32_t i_in  = ((int32_t)adc_measurements.i_in_ma * regulator_is_gain_permille) / 1000
                              + regulator_is_offset_ma;
        const int32_t p_out = (int32_t)((v_out_mv * (uint32_t)i_out) / 1000u);   /* < 70000 * 5500 */
        const int32_t p_in  = (int32_t)((v_in_mv * (uint32_t)i_in) / 1000u);     /* < 70000 * 13200 */
        regulator_i_out_filt_ma += (i_out - regulator_i_out_filt_ma) / (1 << POWER_FILTER_SHIFT);
        regulator_i_in_filt_ma  += (i_in  - regulator_i_in_filt_ma)  / (1 << POWER_FILTER_SHIFT);
        regulator_p_out_mw      += (p_out - regulator_p_out_mw)      / (1 << POWER_FILTER_SHIFT);
        regulator_p_in_mw       += (p_in  - regulator_p_in_mw)       / (1 << POWER_FILTER_SHIFT);
        int32_t il = ((int32_t)adc_measurements.i_inductor_ma * regulator_il_gain_permille) / 1000
                     + regulator_il_offset_ma;
        /* IL_MON is not converted since 2026-10-22 (adc_monitor.c): it
         * reads 0, and the clipping correction is only for a real reading. */
        if (regulator_ccm_active && adc_measurements.i_inductor_ma != 0u)
        {
            const float ripple_a = buck_ccm_ripple_a((float)v_in_mv * 1e-3f, (float)v_out_mv * 1e-3f,
                                                     regulator_on_time_ns, (float)INDUCTOR_VALUE_NH * 1e-9f);
            il = (int32_t)(1e3f * buck_ccm_unclip_a((float)il * 1e-3f, ripple_a));
        }
        regulator_il_ma          = il;
        regulator_il_avg_ma     += (il    - regulator_il_avg_ma)     / (1 << POWER_FILTER_SHIFT);
    }
    /* The limit's ID_MON: the newest ADC2 scan (ADC_ID_LIMIT_SCANS, adc_monitor.h), whose 0.34 ms lag the CCM
     * limit into the pack tolerates; the 8-scan mean's 2.3 ms made it oscillate (bench 2026-11-09 section 15).
     * regulator_ccm_ilim_fast 0 goes back to the 8-scan mean. */
    const int32_t id_raw_ma = (int32_t)(regulator_ccm_ilim_fast ? adc_measurements.i_out_lim_ma
                                                                 : adc_measurements.i_out_ma);
    const int32_t i_lim_meas_ma = (regulator_ccm_ilim_src == 1u)
        ? (id_raw_ma * regulator_id_gain_permille) / 1000 + regulator_id_offset_ma
        : regulator_il_ma;
    regulator_ccm_i_lim_meas_ma = i_lim_meas_ma;
    regulator_ccm_i_avg_ma += (i_lim_meas_ma - regulator_ccm_i_avg_ma) / (1 << POWER_FILTER_SHIFT);

    /* --- 5d0. Limit ramp (regulator_ccm_ilim_ramp_ma_s, 0 off): moves
     * regulator_ccm_ilim_ma toward regulator_ccm_ilim_target_ma at that rate
     * every cycle, so a sweep is continuous at the PID rate and needs no SWD
     * writes while it runs (2026-11-12, DCM to CCM ramps on the pack).  It
     * starts from the limit as it stands, never writes 0 ("no limit"), and
     * stop and fault clear the rate.  Exact: the state is mA x cycles/s. --- */
    if (regulator_ccm_ilim_ramp_ma_s != 0u)
    {
        const int32_t hz = (int32_t)PID_EXECUTION_RATE_HZ;
        const int32_t q_tgt = (int32_t)(regulator_ccm_ilim_target_ma != 0u ? regulator_ccm_ilim_target_ma : 1u) * hz;
        if (ilim_ramp_q < 0)
        {
            ilim_ramp_q = (int32_t)(regulator_ccm_ilim_ma != 0u ? regulator_ccm_ilim_ma : 1u) * hz;
        }
        const int32_t step = (int32_t)regulator_ccm_ilim_ramp_ma_s;
        if (ilim_ramp_q < q_tgt)      { ilim_ramp_q = (q_tgt - ilim_ramp_q > step) ? ilim_ramp_q + step : q_tgt; }
        else if (ilim_ramp_q > q_tgt) { ilim_ramp_q = (ilim_ramp_q - q_tgt > step) ? ilim_ramp_q - step : q_tgt; }
        regulator_ccm_ilim_ma = (uint16_t)((ilim_ramp_q + hz / 2) / hz);
    }
    else
    {
        ilim_ramp_q = -1;
    }

    /* --- 5d. Current limit (regulator_ccm_ilim_ma, buck_ccm_limit) on
     * CCM's current, in CCM and DCM alike (2026-11-06): v_lim lowers the
     * reference of whichever loop runs, so a CCM entry or exit keeps the
     * limit, and a PPS fold need not force CCM (a fast drop in V_out needs
     * DCM).  Its anti-windup clamp is last cycle's, from the loop that ran:
     * CCM's duty clamp, or the DCM command at 0 or its ceiling.
     *
     * The entry's open-loop window (regulator_ccm_entry_blind, 2026-11-13):
     * while it lasts the limit's state holds as the entry set it and the law
     * runs on the latched V_out (buck_ccm_blind_begin).  At its end, or early
     * once ID_MON reads over the limit, the limit is re-seated on the V_out
     * read in CCM, its slew starts from the current read in CCM, and step 6c
     * hands the law over bumplessly (buck_ccm_blind_end). --- */
    bool ccm_blind_end_now = false;
    if (!regulator_ccm_active) { ccm_blind_left = 0u; }
    else if (ccm_blind_left != 0u)
    {
        /* the guard: ID_MON CCM_BLIND_GUARD_MA over the larger of the limit and the entry's current (an
         * entry at the limit must not end it on noise) */
        const int32_t base = (regulator_ccm_ilim_ma != 0u && (int32_t)regulator_ccm_ilim_ma > ccm_blind_i0_ma)
                             ? (int32_t)regulator_ccm_ilim_ma : ccm_blind_i0_ma;
        const bool over = i_lim_meas_ma > base + (int32_t)CCM_BLIND_GUARD_MA;
        if (--ccm_blind_left == 0u || over)
        {
            if (over && ccm_blind_left != 0u) { regulator_ccm_blind_early++; }
            ccm_blind_left    = 0u;
            ccm_blind_end_now = true;
            if (ilim_state.limiting)
            {
                buck_ccm_limit_from(&ilim_state, (float)effective_setpoint_mv * 1e-3f, (float)v_out_mv * 1e-3f);
                if (regulator_ccm_ilim_slew_ma_ms != 0u && ilim_state.limiting)
                {
                    buck_ccm_limit_slew_from(&ilim_state, (float)i_lim_meas_ma * 1e-3f);
                }
            }
        }
    }
    if (ccm_blind_left == 0u)
    {
        /* Stored, not rebuilt: a compound literal zero-filled all 12 fields with memset every tick
         * (2026-12-12).  The fields not written here stay 0, as they were in the literal. */
        static BuckCcmGains lim_g = { .dt_lim_s = 1.0f / (float)PID_EXECUTION_RATE_HZ };
        lim_g.ilim_a = (float)regulator_ccm_ilim_ma * 1e-3f;
        lim_g.kl     = regulator_ccm_active ? regulator_ccm_ilim_kl_ccm : regulator_ccm_ilim_kl;
        /* mA/ms is A/s; 0 out of CCM ends a slew at the next call */
        lim_g.slew_a_s = regulator_ccm_active ? (float)regulator_ccm_ilim_slew_ma_ms : 0.0f;
        const uint8_t was_limiting = ilim_state.limiting;
        buck_ccm_limit(&ilim_state, &lim_g, (float)effective_setpoint_mv * 1e-3f, (float)v_out_mv * 1e-3f,
                       (float)i_lim_meas_ma * 1e-3f);
        regulator_ccm_limiting = ilim_state.limiting;
        regulator_ccm_v_lim_mv = ilim_state.limiting ? ilim_state.v_lim_v * 1e3f : 0.0f;
        if (ilim_state.limiting && !was_limiting) { regulator_ccm_limit_entries++; }
        regulator_ccm_ilim_eff_ma = ilim_state.slewing ? (uint16_t)(ilim_state.ilim_slew_a * 1e3f) : 0u;
        /* a climb re-seated mid-run (buck_ccm_limit): the law's u takes the difference, so the duty holds */
        if (ilim_state.du_v != 0.0f)
        {
            float u = ccm_state.u_v + ilim_state.du_v;
            if (u > (float)CCM_U_MAX_MV * 1e-3f) { u = (float)CCM_U_MAX_MV * 1e-3f; }
            if (u < (float)CCM_U_MIN_MV * 1e-3f) { u = (float)CCM_U_MIN_MV * 1e-3f; }
            ccm_state.u_v    = u;
            ilim_state.du_v  = 0.0f;
        }
    }
    /* The reference both loops track: the setpoint, or v_lim below it. */
    const float v_cmd_mv = ilim_state.v_cmd_v * 1e3f;

    /* The skip band (step 7b). */
    uint32_t skip_above_mv = (effective_setpoint_mv * regulator_skip_above_permille) / 1000u;
    if (skip_above_mv < PULSE_SKIP_ABOVE_MV) { skip_above_mv = PULSE_SKIP_ABOVE_MV; }

    /* --- 5u. Unified modulation (unified_control.h, plans/zvs-unified-modulation.md) ---
     * With uc_enable, once the output is connected and DCM is running, one
     * edge law for every V_in / V_out: the loop's current command becomes
     * the period's charge, both legs switch every period.  It does the rest
     * of this cycle itself (safety, log) and returns. */
    if (unified_cycle(v_in_mv, v_out_mv, commanded_mv, effective_setpoint_mv, v_cmd_mv))
    {
        return;
    }

    PCP(6);
    /* --- 5b. Buck forced CCM: enter and leave (regulator_config.h section
     * 6b).  Enter when the DCM loop's command reaches CCM_ENTER_PCT of the
     * DCM ceiling with the output connected; leave on light load (filtered
     * IL_MON), V_out held over CCM_OVER_BAND (DCM then skips), V_in rising
     * (regeneration), or a switch, mode or enable change.  The DCM loop's
     * integrator is held in CCM and preset to the load current on exit. --- */
    /* 3b's buck -> buck-boost with buck CCM running (regulator_ccm_kind_switch): change the mode in place when
     * buck-boost calls for band or boost CCM at this setpoint (the kind follows below), else leave CCM as
     * before (MODE exit, DCM, then the mode change). */
    if (ccm_mode_switch && regulator_ccm_kind == CCM_KIND_BUCK)
    {
        ccm_mode_switch = false;
        const uint8_t to = ccm_kind_for(REGULATOR_MODE_BUCK_BOOST, effective_setpoint_mv, v_in_mv, CCM_KIND_NONE);
        if (ccm_switch_ok(CCM_KIND_BUCK, to, REGULATOR_MODE_BUCK_BOOST) && regulator_ccm_enable &&
            !softstart_active && target_voltage_mv >= regulator_commanded_mv)
        {
            ccm_mode_in_place(REGULATOR_MODE_BUCK_BOOST, v_out_mv, commanded_mv);
        }
        else { ccm_exit_request = REGULATOR_CCM_EXIT_MODE; }
    }
    /* The kind this mode and setpoint call for (ccm_kind_for), and its timing. */
    uint8_t ccm_want = ccm_kind_for(regulator_mode, effective_setpoint_mv, v_in_mv, regulator_ccm_kind);
    /* An upward switch (ccm_switch_ok) waits for the law's own reference, as 3b's mode change: until it gets
     * there the running kind holds (no exit).  Band -> boost at a setpoint the reference had not reached
     * pinned boost at its shortest pulse, V_out 0.8-1.0 V over the reference for 5-6 ms (bench 2026-11-14). */
    if (regulator_ccm_active && ccm_want != regulator_ccm_kind &&
        ccm_kind_rank(ccm_want) > ccm_kind_rank(regulator_ccm_kind) &&
        ccm_switch_ok(regulator_ccm_kind, ccm_want, regulator_mode) &&
        ccm_kind_for(regulator_mode, ccm_ref_mv(effective_setpoint_mv), v_in_mv, regulator_ccm_kind) == regulator_ccm_kind)
    {
        ccm_want = regulator_ccm_kind;
    }
    uint8_t ccm_k = regulator_ccm_active ? regulator_ccm_kind : ccm_want;
    BuckCcmTimingCfg ccm_cfg;
    ccm_timing_cfg(&ccm_cfg, ccm_k);
    /* Straight to the kind wanted where the only exit would have been MODE (regulator_ccm_kind_switch,
     * ccm_switch_ok: upward only).  Band -> boost: the same law with n in output volts, so u and the limit
     * carry over and only the edges change.  Buck -> band / boost: a different law; u starts from an entry's
     * guess on the present reference, and the entry's open-loop window covers the change (5d re-seats and
     * hands over at its end, as at an entry). */
    if (regulator_ccm_active && ccm_want != regulator_ccm_kind && ccm_exit_request == REGULATOR_CCM_EXIT_NONE &&
        regulator_ccm_enable && !softstart_active && target_voltage_mv >= regulator_commanded_mv &&
        (output_switch_on || switch_pulse_active) && ccm_kind_rank(ccm_want) > ccm_kind_rank(regulator_ccm_kind) &&
        ccm_switch_ok(regulator_ccm_kind, ccm_want, regulator_mode))
    {
        BuckCcmTimingCfg to_cfg;
        ccm_timing_cfg(&to_cfg, ccm_want);
        if (ccm_cfg_valid(&to_cfg, ccm_want))
        {
            const uint8_t from = regulator_ccm_kind;
            regulator_ccm_kind = ccm_want;
            regulator_ccm_kind_switches++;
            regulator_ccm_kind_switch_last = (uint8_t)((from << 4) | ccm_want);
            ccm_k   = ccm_want;
            ccm_cfg = to_cfg;
            ccm_dwell        = 0u;   /* the entry's grace on the over-band exit */
            ccm_over_count   = 0u;
            ccm_clamp_cycles = 0u;
            if (from == CCM_KIND_BUCK)
            {
                const float u0 = ccm_u0_guess(ccm_want, &ccm_cfg, effective_setpoint_mv, v_out_mv,
                                              ilim_state.v_cmd_v * 1e3f);
                buck_ccm_reset(&ccm_state, u0, (float)effective_setpoint_mv * 1e-3f, (float)v_out_mv * 1e-3f);
                if (regulator_ccm_entry_blind != 0u)
                {
                    buck_ccm_blind_begin(&ccm_state, (float)v_out_mv * 1e-3f);
                    ccm_blind_left  = regulator_ccm_entry_blind;
                    ccm_blind_i0_ma = i_lim_meas_ma;
                }
            }
        }
    }
    /* Downward (regulator_ccm_down): boost -> band, band -> buck, when the law's reference falls past the
     * running kind's threshold (ccm_kind_for on the reference), or when the kind sits at its shortest pulse
     * with V_out over the reference for CCM_FLOOR_CYCLES (it can go no lower: band's floor measured about
     * 22.3 V, boost's 25.2 V at 1 A, both above their model thresholds).  Band -> buck only within buck's
     * reach (the entry's V_in x D_max test).  3b's buck-boost -> buck with band running ends here too: the
     * switch, else the MODE exit. */
    if (regulator_ccm_active && regulator_ccm_down && regulator_ccm_kind != CCM_KIND_BUCK)
    {
        const uint32_t ref_mv = ccm_ref_mv(effective_setpoint_mv);
        const bool shortest = ccm_state.t_on_ticks <= buck_ccm_ticks(boost_ccm_min_on_ns(&ccm_cfg)) + 1u;
        if (shortest && !ccm_state.blind && v_out_mv > ref_mv) { if (ccm_floor_cycles < 0xFFu) { ccm_floor_cycles++; } }
        else                                                    { ccm_floor_cycles = 0u; }
        const bool at_floor = ccm_floor_cycles >= CCM_FLOOR_CYCLES;
        uint8_t to = CCM_KIND_NONE;
        RegulatorMode to_mode = regulator_mode;
        BuckCcmTimingCfg to_cfg;
        if (regulator_ccm_kind == CCM_KIND_BOOST && regulator_mode == REGULATOR_MODE_BUCK_BOOST)
        {
            const uint8_t k = ccm_kind_for(REGULATOR_MODE_BUCK_BOOST, ref_mv, v_in_mv, CCM_KIND_BOOST);
            if (at_floor || k == CCM_KIND_BAND || k == CCM_KIND_NONE) { to = CCM_KIND_BAND; }
        }
        else if (regulator_ccm_kind == CCM_KIND_BAND && regulator_mode == REGULATOR_MODE_BUCK_BOOST)
        {
            const uint8_t k = ccm_kind_for(REGULATOR_MODE_BUCK_BOOST, ref_mv, v_in_mv, CCM_KIND_BAND);
            if (at_floor || k == CCM_KIND_NONE || ccm_mode_switch)
            {
                ccm_timing_cfg(&to_cfg, CCM_KIND_BUCK);
                const uint32_t cap_mv = ((v_in_mv * buck_ccm_max_on_ns(&to_cfg)) / to_cfg.period_ns)   /* u32: VPERIOD_PRODUCT_FITS */;
                if ((uint64_t)ref_mv * 100u <= (uint64_t)cap_mv * CCM_DUTY_ENTER_PCT)
                {
                    to = CCM_KIND_BUCK;
                    to_mode = REGULATOR_MODE_BUCK;
                }
            }
        }
        if (to != CCM_KIND_NONE && ccm_exit_request == REGULATOR_CCM_EXIT_NONE && regulator_ccm_enable &&
            !softstart_active && (output_switch_on || switch_pulse_active) &&
            ccm_switch_ok(regulator_ccm_kind, to, to_mode))
        {
            ccm_timing_cfg(&to_cfg, to);
            if (ccm_cfg_valid(&to_cfg, to))
            {
                const uint8_t from = regulator_ccm_kind;
                if (to_mode != regulator_mode) { ccm_mode_in_place(to_mode, v_out_mv, commanded_mv); }
                regulator_ccm_kind = to;
                regulator_ccm_kind_switches++;
                regulator_ccm_kind_switch_last = (uint8_t)((from << 4) | to);
                ccm_want = to;
                ccm_k    = to;
                ccm_cfg  = to_cfg;
                ccm_dwell        = 0u;
                ccm_over_count   = 0u;
                ccm_clamp_cycles = 0u;
                ccm_floor_cycles = 0u;
                if (to == CCM_KIND_BUCK)
                {
                    /* a different law: an entry's guess and the window, as buck -> band; and in 6c buck's
                     * Timer A / B sources (band's writer replaced them) under the same update hold */
                    const float u0 = ccm_u0_guess(CCM_KIND_BUCK, &ccm_cfg, effective_setpoint_mv, v_out_mv,
                                                  ilim_state.v_cmd_v * 1e3f);
                    buck_ccm_reset(&ccm_state, u0, (float)effective_setpoint_mv * 1e-3f, (float)v_out_mv * 1e-3f);
                    if (regulator_ccm_entry_blind != 0u)
                    {
                        buck_ccm_blind_begin(&ccm_state, (float)v_out_mv * 1e-3f);
                        ccm_blind_left  = regulator_ccm_entry_blind;
                        ccm_blind_i0_ma = i_lim_meas_ma;
                    }
                    ccm_buck_legs = true;
                }
                ccm_mode_switch = false;
            }
        }
    }
    else { ccm_floor_cycles = 0u; }
    if (ccm_mode_switch) { ccm_exit_request = REGULATOR_CCM_EXIT_MODE; }   /* 3b's change, no switch: exit */
    /* Boost CCM whose DCM fallback is buck-boost (both legs pulsing, high
     * peaks) wins from a few hundred mA; buck and plain boost only near the
     * DCM ceiling (plans/scripts/ccm_bb.py crossover table). */
    const bool ccm_bb_fallback = (ccm_k == CCM_KIND_BOOST || ccm_k == CCM_KIND_BAND) &&
                                 (regulator_mode == REGULATOR_MODE_BUCK_BOOST);
    bool ccm_enter_now = false, ccm_exit_now = false;
    ccm_exit_handover = false;
    /* Peak current mode as the buck's CCM (PCMC_CCM_ONLY), no duty law.
     * regulator_pcmc_ccm_switch_first 1: DCM below the load band, the same
     * Schmitt band as auto CCM: in when DCM's command reaches CCM_ENTER_PCT of
     * the DCM ceiling (output switch settled, not ramping down), out on
     * LIGHT_LOAD under CCM_EXIT_PCT after CCM_MIN_DWELL, back no sooner than
     * CCM_REENTRY_HOLD.  0: from the first cycle of a start (bench 2026-11-22),
     * no exit to DCM but the safety ones. */
    const bool pcmc_only = (regulator_pcmc_ccm >= PCMC_CCM_ONLY) && regulator_ccm_enable != 0u;
    /* Mode 3 (PCMC_CCM_DE): peak current mode in DCM too, down to the floor's
     * full-rate load I_fl; the duty law's DCM below it (switch-first always). */
    const bool pcmc_de = pcmc_only && regulator_pcmc_ccm == PCMC_CCM_DE;
    const bool pcmc_switch_first = regulator_pcmc_ccm_switch_first || pcmc_de;
    /* Mode 3's floor: I_fl and its command move with V_in and V_out only (PCMC_DE_V_DB_MV) */
    static float    pcmc_de_ifl_c = 0.0f;
    static uint32_t pcmc_de_ifl_vin = 0u, pcmc_de_ifl_vout = 0u;
    static uint16_t pcmc_de_ifl_min_on = 0u;
    static bool     pcmc_de_ifl_ok = false;
    if (!pcmc_de)
    {
        pcmc_de_ifl_ok = false;
        pcmc_de_ifl_c  = 0.0f;
        regulator_pcmc_de_ifl_ma   = 0u;
        regulator_pcmc_de_floor_ma = 0.0f;
    }
    else if (!pcmc_de_ifl_ok || absdiff_u32(v_in_mv, pcmc_de_ifl_vin) > PCMC_DE_V_DB_MV ||
             absdiff_u32(v_out_mv, pcmc_de_ifl_vout) > PCMC_DE_V_DB_MV || pcmc_de_ifl_min_on != regulator_pcmc_de_min_on_ns)
    {
        uint32_t t_ff_ns = (v_in_mv > 0u) ? ((sw_period_ns * v_out_mv) / v_in_mv)   /* u32: VPERIOD_PRODUCT_FITS */ : 0u;
        if (t_ff_ns < ccm_cfg.min_on_ns)          { t_ff_ns = ccm_cfg.min_on_ns; }
        if (t_ff_ns > buck_ccm_max_on_ns(&ccm_cfg)) { t_ff_ns = buck_ccm_max_on_ns(&ccm_cfg); }
        pcmc_de_ifl_c      = pcmc_de_ifl_ma(v_in_mv, v_out_mv, sw_period_ns);
        pcmc_de_ifl_vin    = v_in_mv;
        pcmc_de_ifl_vout   = v_out_mv;
        pcmc_de_ifl_min_on = regulator_pcmc_de_min_on_ns;
        pcmc_de_ifl_ok     = true;
        regulator_pcmc_de_ifl_ma   = (uint16_t)pcmc_de_ifl_c;
        regulator_pcmc_de_floor_ma = pcmc_de_floor_cmd_ma(v_in_mv, v_out_mv, t_ff_ns);
    }
    const float pcmc_de_ifl = pcmc_de_ifl_c;
    /* On the floor this cycle (last cycle's command, the PID's clamp). */
    if (pcmc_de && regulator_ccm_active && ccm_dwell > 0u && ilim_state.clamp < 0)
    {
        if (pcmc_de_floor_cycles < 0xFFFFu) { pcmc_de_floor_cycles++; }
    }
    else { pcmc_de_floor_cycles = 0u; }
    if (!output_switch_on)                       { ccm_switch_cycles = 0u; }
    else if (ccm_switch_cycles < CCM_SWITCH_SETTLE) { ccm_switch_cycles++; }
    /* V_in x the longest CCM duty: the most the buck can make in CCM. */
    const uint32_t ccm_v_cap_mv = ((v_in_mv * buck_ccm_max_on_ns(&ccm_cfg)) / ccm_cfg.period_ns)   /* u32: VPERIOD_PRODUCT_FITS */;
    if (ccm_hold != 0u) { ccm_hold--; }
    if (regulator_ccm_active)
    {
        /* Over the skip band: DCM's skipping clamps, CCM cannot.  Twice
         * the band for CCM_ENTRY_GRACE after an entry. */
        uint32_t band_mv = (effective_setpoint_mv * CCM_OVER_BAND_PCT) / 100u;
        if (band_mv < CCM_OVER_BAND_MIN_MV) { band_mv = CCM_OVER_BAND_MIN_MV; }
        if (band_mv < skip_above_mv)        { band_mv = skip_above_mv; }
        const uint32_t over_mv = (ccm_dwell < CCM_ENTRY_GRACE) ? 2u * band_mv : band_mv;
        if (v_out_mv > effective_setpoint_mv + over_mv) { if (ccm_over_count < 0xFFFFu) { ccm_over_count++; } }
        else                                                  { ccm_over_count = 0u; }
        RegulatorCcmExit why = REGULATOR_CCM_EXIT_NONE;
        if (ccm_ov_cut_pending != 0u)                      { why = REGULATOR_CCM_EXIT_OV_CUT; }   /* outputs already off */
        else if (ccm_exit_request != REGULATOR_CCM_EXIT_NONE) { why = ccm_exit_request; }
        else if (!regulator_ccm_enable)                    { why = REGULATOR_CCM_EXIT_DISABLED; }
        else if (!pcmc_only && !regulator_ccm_down && target_voltage_mv < regulator_commanded_mv)
                                                           { why = REGULATOR_CCM_EXIT_RAMP_DOWN; }
        else if (ccm_want != regulator_ccm_kind)          { why = REGULATOR_CCM_EXIT_MODE; }
        /* A SWITCH_PULSE keeps CCM: its reconnect is the bench's load step. */
        else if (!pcmc_only && (softstart_active || (!output_switch_on && !switch_pulse_active)))
                                                           { why = REGULATOR_CCM_EXIT_SWITCH; }
        else if (!ccm_cfg_valid(&ccm_cfg, ccm_k))         { why = REGULATOR_CCM_EXIT_BAD_CONFIG; }
        else if (v_in_mv > ccm_vin0_mv + CCM_VIN_RISE_MV)  { why = REGULATOR_CCM_EXIT_VIN_RISE; }
        else if ((!pcmc_only || pcmc_switch_first) && ccm_over_count >= CCM_OVER_BAND_CYCLES)
                                                           { why = REGULATOR_CCM_EXIT_OVER_BAND; }
        /* Mode 3 on its floor, not skipping: over the band at once (the floor
         * cannot come down), or after PCMC_DE_FLOOR_EXIT_CYCLES (the load is
         * under I_fl).  Skipping, it stays (step 5's skip). */
        else if (pcmc_de && !regulator_pcmc_de_skip_enable && pcmc_de_floor_cycles > 0u &&
                 (ccm_over_count > 0u || pcmc_de_floor_cycles >= PCMC_DE_FLOOR_EXIT_CYCLES))
        {
            why = (ccm_over_count > 0u) ? REGULATOR_CCM_EXIT_OVER_BAND : REGULATOR_CCM_EXIT_LIGHT_LOAD;
            regulator_pcmc_de_floor_exits++;
        }
        else if (ccm_clamp_cycles >= CCM_DUTY_CLAMP_CYCLES) { why = REGULATOR_CCM_EXIT_DUTY; }
        else if ((!pcmc_only || pcmc_switch_first) &&
                 regulator_ccm_enable != CCM_ENABLE_FORCED && ccm_dwell >= CCM_MIN_DWELL &&
                 ((ccm_bb_fallback && (float)regulator_ccm_i_avg_ma < (float)CCM_BOOST_EXIT_MA) ||
                  (pcmc_de && !regulator_pcmc_de_skip_enable &&
                   (float)regulator_ccm_i_avg_ma * 100.0f < (float)regulator_pcmc_de_exit_pct * pcmc_de_ifl) ||
                  (!ccm_bb_fallback && !pcmc_de &&
                   (float)regulator_ccm_i_avg_ma * 100.0f < (float)CCM_EXIT_PCT * i_max_ma)))
        {
            why = REGULATOR_CCM_EXIT_LIGHT_LOAD;
        }
        if (why != REGULATOR_CCM_EXIT_NONE)
        {
            ccm_exit_handover = regulator_ccm_handover && regulator_ccm_kind == CCM_KIND_BUCK &&
                                why != REGULATOR_CCM_EXIT_BAD_CONFIG;
            ccm_leave(why);
            ccm_exit_now = true;
            ccm_exit_request = REGULATOR_CCM_EXIT_NONE;
            ccm_mode_settle  = CCM_MODE_SETTLE;
            /* The DCM loop restarts at the measured load: the lower of CCM's
             * filtered current and the newest per-cycle reading, so a load
             * that has just dropped is not seeded at the filter's lag (bench
             * 2026-11-15: 1586 mA into 13 mA, SW_OVP at 15 V).  Handover: plus
             * DCM's offset over the load (learned at the entry, or the table's
             * after a drop); else at least 30 % of the ceiling (too low sags
             * the output, too high is clipped by skipping). */
            const uint32_t dsp = (effective_setpoint_mv > ccm_dcm_add_sp_mv)
                               ? effective_setpoint_mv - ccm_dcm_add_sp_mv : ccm_dcm_add_sp_mv - effective_setpoint_mv;
            const float add_learned = (ccm_dcm_add_ma >= 0 && dsp <= CCM_EXIT_DCM_LEARN_MV) ? (float)ccm_dcm_add_ma : -1.0f;
            const float i0 = buck_ccm_exit_seed_ma((float)regulator_ccm_i_avg_ma, (float)i_lim_meas_ma,
                                                   regulator_ccm_handover != 0u, add_learned,
                                                   (float)ccm_exit_dcm_add_ma(v_out_mv), 0.3f * i_max_ma, i_max_ma);
            regulator_ccm_exit_i0_ma = (int16_t)i0;
            pid_state.integrator     = i0;
            pid_state.previous_error = 0.0f;
        }
        else if (ccm_dwell < 0xFFFFu) { ccm_dwell++; }
    }
    else if ((pcmc_only && ccm_want == CCM_KIND_BUCK && regulator_mode == REGULATOR_MODE_BUCK &&
              ccm_hold == 0u && ccm_cfg_valid(&ccm_cfg, ccm_want) &&
              ccm_exit_request == REGULATOR_CCM_EXIT_NONE &&
              (!pcmc_switch_first ||
               (output_switch_on && !softstart_active && ccm_switch_cycles >= CCM_SWITCH_SETTLE &&
                target_voltage_mv >= regulator_commanded_mv &&
                /* Mode 3 enters on the measured current, the exit's own scale: DCM's command reads ~45 %
                 * over it at 7 V, which put the entry under the exit and chattered ~30 handovers/s at
                 * 7-9 V PPS (bench 2026-11-30 stress). */
                /* ...and never over the band: with I_fl ~30 mA at 20 V it re-entered 1 ms after each
                 * OVER_BAND exit, ~500 times, V_out held at 21.1 V after 28 -> 20 V EPR (same stress). */
                (pcmc_de ? (pcmc_de_ifl > 0.0f && v_out_mv <= effective_setpoint_mv + skip_above_mv / 2u &&
                            (float)regulator_ccm_i_avg_ma * 100.0f >= (float)regulator_pcmc_de_enter_pct * pcmc_de_ifl)
                         : (regulator_i_cmd_ma * 100.0f >= (float)CCM_ENTER_PCT * i_max_ma)))) &&
              effective_setpoint_mv * 100u <= ccm_v_cap_mv * CCM_DUTY_ENTER_PCT) ||
             (!pcmc_only &&
             regulator_ccm_enable && ccm_want != CCM_KIND_NONE && !softstart_active &&
             output_switch_on && ccm_hold == 0u && ccm_cfg_valid(&ccm_cfg, ccm_want) &&
             ccm_exit_request == REGULATOR_CCM_EXIT_NONE &&
             target_voltage_mv >= regulator_commanded_mv &&
             ccm_switch_cycles >= CCM_SWITCH_SETTLE &&
             v_out_mv <= effective_setpoint_mv + skip_above_mv / 2u &&
             (ccm_want != CCM_KIND_BUCK || effective_setpoint_mv * 100u <= ccm_v_cap_mv * CCM_DUTY_ENTER_PCT) &&
             (regulator_ccm_enable == CCM_ENABLE_FORCED ||
              (ccm_bb_fallback ? (regulator_i_cmd_ma >= (float)CCM_BOOST_ENTER_MA)
                               : (regulator_i_cmd_ma * 100.0f >= (float)CCM_ENTER_PCT * i_max_ma)))))
    {
        /* With the watchdog ISR held off: never enter with Q1 skipped, and
         * from here the window stays open (step 7b). */
        __disable_irq();
        if (regulator_pulses_skipped == 0u)
        {
            regulator_ccm_active = 1u;
            regulator_ccm_kind   = ccm_want;
            ccm_ov_cut_pending   = 0u;   /* a cut that raced the last exit */
            adc_monitor_awd_window(0u, 0xFFFu);
        }
        __enable_irq();
        if (regulator_ccm_active)
        {
            ccm_enter_now = true;
            regulator_ccm_entries++;
            ccm_dwell      = 0u;
            ccm_ocp_count  = 0u;
            ccm_over_count = 0u;
            ccm_clamp_cycles = 0u;
            ccm_vin0_mv   = v_in_mv;
            /* DCM's command over the measured current, for the exit's restart */
            {
                const int32_t add = (int32_t)regulator_i_cmd_ma - regulator_ccm_i_avg_ma;
                ccm_dcm_add_ma    = (add < 0) ? 0 : ((add > 400) ? 400 : add);
                ccm_dcm_add_sp_mv = effective_setpoint_mv;
            }
            /* With a limit set, the reference starts at V_out and the limit
             * walks it up (buck_ccm_limit_from): the voltage law would
             * otherwise drive the gap to V_ref at once (2026-11-09 section
             * 17).  regulator_ccm_entry_ramp 0: the reference starts at V_ref. */
            /* (PCMC_CCM_ONLY enters at a start: the soft-start ramp is the reference's walk from 0.) */
            if (regulator_ccm_entry_ramp && regulator_ccm_ilim_ma != 0u && !pcmc_only)
            {
                buck_ccm_limit_from(&ilim_state, (float)effective_setpoint_mv * 1e-3f, (float)v_out_mv * 1e-3f);
                /* and the limit itself rises from the present current (regulator_ccm_ilim_slew_ma_ms,
                 * battery build): a step to it overran into the stiff pack path (bench 2026-11-12,
                 * SW_OCP 7.4 ms into a 5 A forced entry; buck_ccm_limit_slew_from) */
                if (regulator_ccm_ilim_slew_ma_ms != 0u && ilim_state.limiting && regulator_ccm_entry_blind == 0u)
                {
                    buck_ccm_limit_slew_from(&ilim_state, (float)i_lim_meas_ma * 1e-3f);
                }   /* with the open-loop window, the slew starts at its end (5d) */
            }
            const float v_entry_mv = ilim_state.v_cmd_v * 1e3f;   /* the reference the law starts on */
            /* Bumpless: the first duty reproduces the measured V_out
             * (the feedforward is built on V_ref), plus the integrator this
             * band last ran with, scaled to V_ref (CCM_U0_*). */
            const float u0 = ccm_u0_guess(ccm_want, &ccm_cfg, effective_setpoint_mv, v_out_mv, v_entry_mv);
            buck_ccm_reset(&ccm_state, u0, (float)effective_setpoint_mv * 1e-3f, (float)v_out_mv * 1e-3f);
            /* Open-loop window: the law holds this first duty's guess (V_in feedforward only) for
             * regulator_ccm_entry_blind PID cycles, then step 5d re-seats and 6c hands over. */
            if (regulator_ccm_entry_blind != 0u && !pcmc_only)
            {
                buck_ccm_blind_begin(&ccm_state, (float)v_out_mv * 1e-3f);
                ccm_blind_left  = regulator_ccm_entry_blind;
                ccm_blind_i0_ma = i_lim_meas_ma;
            }
        }
    }

    PCP(7);
    /* --- 5c. CCM over-current (SW_OCP) on CCM's filtered current: the
     * backstop behind the current limit (6c), CCM_OCP_MA_DEFAULT.  On
     * ID_MON the level is at most its full scale (CCM_OCP_FS_SWING_MA):
     * a higher one could never trip. --- */
    regulator_ccm_ocp_fs_ma = ((int32_t)(ADC_ID_FULL_SCALE_MA - CCM_OCP_FS_SWING_MA) * regulator_id_gain_permille) / 1000
                              + regulator_id_offset_ma;
    const int32_t ocp_level_ma = (regulator_ccm_ilim_src == 1u && regulator_ccm_ocp_fs_ma < (int32_t)regulator_ccm_ocp_ma)
                                 ? regulator_ccm_ocp_fs_ma : (int32_t)regulator_ccm_ocp_ma;
    if (regulator_ccm_active && regulator_ccm_i_avg_ma > ocp_level_ma)
    {
        if (++ccm_ocp_count >= CCM_OCP_CYCLES)
        {
            record_fault_snapshot(v_out_mv, v_in_mv, commanded_mv);
            enter_fault(REGULATOR_FAULT_SW_OCP);
            return;
        }
    }
    else
    {
        ccm_ocp_count = 0u;
    }

    /* Buck CCM peak current mode (step 6c) this cycle: buck kind, past the
     * entry's open-loop window, not on an entry, exit or kind-change cycle,
     * and with periods free of Q4's refresh. */
    const bool pcmc_ccm_run = regulator_pcmc_ccm && regulator_ccm_active && !ccm_enter_now && !ccm_exit_now &&
                              !ccm_buck_legs && regulator_mode == REGULATOR_MODE_BUCK &&
                              regulator_ccm_kind == CCM_KIND_BUCK && ccm_blind_left == 0u &&
                              ccm_cfg.refresh_interval_ns >= 2u * ccm_cfg.period_ns;
    float i_cmd_ma;
    bool pcmc_de_skip = false;   /* mode 3 skips this cycle's pulses (step 6c) */
    if (!pcmc_ccm_run)
    {
        regulator_pcmc_de_skip_active = 0u;
        regulator_pcmc_de_tail_ns     = 0u;
        pcmc_de_skip_last             = false;
    }
    if (regulator_ccm_active && !pcmc_ccm_run)
    {
        i_cmd_ma = (float)i_lim_meas_ma;   /* telemetry: the DCM loop is held */
    }
    else
    {
        /* DCM, or CCM in peak current mode: the same average-current loop.
         * Taking over from the duty law, its integrator starts at the
         * current CCM measures, so the command is continuous. */
        if (pcmc_ccm_run && !pcmc_ccm_was)
        {
            /* mode 2 settles with its command under I_out: seed it there (PCMC_ENTRY_OFFSET_MA_PER_V) */
            const float off_ma = pcmc_only ? (float)regulator_pcmc_entry_offset_ma_per_v * (float)v_out_mv * 1e-3f : 0.0f;
            pid_state.integrator = (float)i_lim_meas_ma - off_ma;
            if (pcmc_de)
            {
                /* Mode 3: the command is the average current in DCM and CCM
                 * (pcmc_de_avg_to_cmd_ma); it starts at the measured current
                 * times the learned command / measured ratio at this V_out
                 * (regulator_pcmc_de_k), never under the floor's I_fl. */
                pid_state.integrator = ((i_lim_meas_ma > 0) ? (float)i_lim_meas_ma : 0.0f) * pcmc_de_k_at(v_out_mv);
                if (pid_state.integrator < pcmc_de_ifl) { pid_state.integrator = pcmc_de_ifl; }
            }
        }
        const float out_max = pcmc_ccm_run ? (float)PCMC_CCM_I_MAX_MA : i_max_ma;
        const float out_min = (pcmc_ccm_run && pcmc_de) ? pcmc_de_ifl
                            : (pcmc_ccm_run && pcmc_only) ? -(float)PCMC_CCM_I_MIN_MA : 0.0f;
        pid_config.output_min = out_min;
        pid_config.output_max = out_max;
        i_cmd_ma = pid_update(&pid_state, &pid_config, v_cmd_mv, (float)v_out_mv);
        ilim_state.clamp = (i_cmd_ma >= out_max) ? 1 : ((i_cmd_ma <= out_min) ? -1 : 0);
        /* Mode 3 on its floor (the load under I_fl): skip this cycle's pulses while V_out is over
         * v_cmd + regulator_pcmc_de_skip_mv, until it is back under a third of that.  Under v_cmd the PI
         * comes off the floor and the pulses run again whatever V_out was. */
        if (pcmc_ccm_run && pcmc_de && regulator_pcmc_de_skip_enable && ilim_state.clamp < 0)
        {
            const uint32_t band_mv = regulator_pcmc_de_skip_active ? regulator_pcmc_de_skip_mv / 3u
                                                                   : regulator_pcmc_de_skip_mv;
            pcmc_de_skip = (float)v_out_mv > v_cmd_mv + (float)band_mv;
        }
        /* Mode 3 over v_cmd by the skip band, whatever the command (a load drop): see
         * regulator_pcmc_de_ov_skip_enable. */
        if (pcmc_ccm_run && pcmc_de && regulator_pcmc_de_ov_skip_enable && !pcmc_de_skip)
        {
            /* its own band, wider than mode 0's skip band: at that 1.5 % one PID cycle's ripple (+212 mV at 15 V)
             * fired it, and the skipped cycle dropped V_out 3.3 V (2026-12-07) */
            float ov_mv = (float)effective_setpoint_mv * (float)regulator_pcmc_de_ov_skip_permille * 1e-3f;
            if (ov_mv < (float)PCMC_DE_OV_SKIP_MIN_MV) { ov_mv = (float)PCMC_DE_OV_SKIP_MIN_MV; }
            const float band_mv = regulator_pcmc_de_skip_active ? 0.5f * ov_mv : ov_mv;
            if ((float)v_out_mv > v_cmd_mv + band_mv)
            {
                /* and the PI down to what the load now takes (the entry seed: measured output current x the
                 * learned ratio, at least the floor's): skipping alone lets the command come back unchanged,
                 * and at no load on 50 uF its pulses overshoot again (2026-12-07: growing 2 V oscillation to
                 * SW_OVP); straight to the floor undershot 3.4 V when the load came back.  Under the floor
                 * the light-load skip above holds V_out. */
                pcmc_de_skip = true;
                float seed = ((i_lim_meas_ma > 0) ? (float)i_lim_meas_ma : 0.0f) * pcmc_de_k_at(v_out_mv);
                if (seed < pcmc_de_ifl) { seed = pcmc_de_ifl; }
                if (seed < pid_state.integrator) { pid_state.integrator = seed; }
                regulator_pcmc_de_ov_skip_cycles++;
            }
        }
        /* Mode 3 settled (past CCM_MIN_DWELL, off the clamps, V_out on its
         * setpoint, over 2 I_fl): learn command / measured for the seed. */
        if (pcmc_ccm_run && pcmc_de && pcmc_ccm_was && ccm_dwell >= CCM_MIN_DWELL && ilim_state.clamp == 0 &&
            regulator_ccm_i_avg_ma > 0 && (float)regulator_ccm_i_avg_ma > 2.0f * pcmc_de_ifl &&
            v_out_mv + 2u * skip_above_mv >= effective_setpoint_mv && v_out_mv <= effective_setpoint_mv + 2u * skip_above_mv)
        {
            uint32_t b = v_out_mv / 1000u;
            if (b >= PCMC_DE_K_BINS) { b = PCMC_DE_K_BINS - 1u; }
            (void)pcmc_de_k_at(v_out_mv);
            float r = i_cmd_ma / (float)regulator_ccm_i_avg_ma;
            if (r < 0.4f) { r = 0.4f; }
            if (r > 1.2f) { r = 1.2f; }
            regulator_pcmc_de_k[b] += (r - regulator_pcmc_de_k[b]) * (1.0f / 4096.0f);
        }
    }

    PcmcCcmCmd pcmc_cmd = {0};   /* buck CCM peak current mode (6c), for the DAC write */

    PCP(8);
    /* --- 6. Modulator: I_cmd -> peak current -> on-time (Timer A/B CMP2) ---
     * The charge this period is Q = I_cmd T_sw, so I_pk = sqrt(2 Q / (L k))
     * and t_on = I_pk L / charge.  Below DCM_MIN_ON_TIME_NS the minimum
     * pulse still runs and pulse skipping (step 7b) holds the output down.
     * Q1 (buck, buck-boost) is on from CMP4 to Timer A CMP2; Q4 (boost,
     * buck-boost) from CMP4 to Timer B CMP2, TB1's set, through the
     * dead-time generator.  In buck-boost both end at the same CMP2.      */
    const float i_pk_a = sqrtf(2.0f * ((i_cmd_ma > 0.0f) ? i_cmd_ma * 1e-3f : 0.0f) * t_sw_s / (l_h * k_per_v));
    uint32_t t_on_ns = (uint32_t)(1e9f * i_pk_a * l_h / chg_v);
    trace_at_limit = (t_on_ns >= t_lim_ns);
    if (t_on_ns > t_lim_ns)           { t_on_ns = t_lim_ns; }
    if (t_on_ns < DCM_MIN_ON_TIME_NS) { t_on_ns = DCM_MIN_ON_TIME_NS; }
    if (!regulator_ccm_active) { regulator_on_time_ns = (uint16_t)t_on_ns; pcmc_de_dcm_ton_ns = t_on_ns; }   /* 6c writes CCM's */
    regulator_i_cmd_ma   = i_cmd_ma;
    regulator_i_pk_ma    = 1e3f * i_pk_a;
    regulator_i_max_ma   = i_max_ma;
    const uint32_t cmp2 = DCM_PULSE_START_TICKS + HRTIM_NS_TO_TICKS_RT(t_on_ns);

    /* --- 6a. Peak current mode in DCM (plans/peak-current-mode.md) ---
     * COMP1 (IL_MON vs DAC3 CH1) ends the pulse at the peak the model asks
     * for, less what L gains in the loop delay (comparator, HRTIM, gate
     * driver: regulator_pcmc_delay_ns, PCMC_DELAY_NS until measured);
     * CMP2 becomes a backstop at 1.25 t_on + 100 ns (at most t_lim).  The
     * threshold must come after the blanking (EEV4 is ignored until CMP1),
     * with 20 % margin: below that the on-time ends the pulse as before.
     * Not with the rectifier on: its window follows the predicted end.
     * DCM's slope is zero (no subharmonic below 50 % of a period's ramp).
     * cmp2 (predicted) still places the ADC sample. */
    uint32_t cmp2_hw = cmp2;
    uint32_t pcmc_dac = 0u;
    regulator_pcmc_active = 0u;
    if (regulator_pcmc_dcm && !regulator_ccm_active && !regulator_sr_enable)
    {
        const float m1_a_per_ns = chg_v / l_h * 1e-9f;
        const float i_pk_on_a   = m1_a_per_ns * (float)t_on_ns;    /* after the clamps */
        const uint32_t blank_ns = (regulator_mode == REGULATOR_MODE_BUCK) ? HRTIM_BLANKING_NS_BUCK
                                                                          : HRTIM_BLANKING_NS_BOOST;
        const float tau_ns = (float)regulator_pcmc_delay_ns;
        if (i_pk_on_a >= 1.2f * m1_a_per_ns * ((float)blank_ns + tau_ns))
        {
            const float i_thr_a = i_pk_on_a - m1_a_per_ns * tau_ns;
            pcmc_dac = IL_MA_TO_DAC_COUNTS((uint32_t)(i_thr_a * 1e3f));
            uint32_t bs_ns = t_on_ns + t_on_ns / 4u + 100u;
            if (bs_ns > t_lim_ns) { bs_ns = t_lim_ns; }
            if (bs_ns < t_on_ns)  { bs_ns = t_on_ns; }
            cmp2_hw = DCM_PULSE_START_TICKS + HRTIM_NS_TO_TICKS_RT(bs_ns);
            regulator_pcmc_backstop_ns = (uint16_t)bs_ns;
            regulator_pcmc_active = 1u;
        }
    }
    {
        HRTIM_Timerx_TypeDef *te = &HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_E];
        const uint32_t c1 = te->CPT1xR & 0xFFFFu, c2 = te->CPT2xR & 0xFFFFu;
        regulator_pcmc_q1_off_ns = (uint16_t)((c1 > DCM_PULSE_START_TICKS)
            ? ((c1 - DCM_PULSE_START_TICKS) * 1000u) / BUCK_CCM_TICKS_PER_US : 0u);
        regulator_pcmc_trip_ns   = (uint16_t)((c2 > DCM_PULSE_START_TICKS)
            ? ((c2 - DCM_PULSE_START_TICKS) * 1000u) / BUCK_CCM_TICKS_PER_US : 0u);
    }

    PCP(9);
    /* --- 6b. Rectifier window (regulator_config.h, SR_*) ---
     * Predicted discharge t_dis = t_on * charge / discharge voltage, the
     * rectifier's discharge voltages (no diode drop).  On one dead time
     * after the pulse ends, off at SR_END_FRACTION_PCT of t_dis less
     * SR_END_MARGIN_NS (the body diode takes the rest), and two dead times
     * before the period ends at the latest.  Shorter than SR_MIN_WINDOW_NS:
     * not switched. */
    uint32_t sr_on_ns = 0u, sr_off_ns = 0u;
    if (regulator_sr_enable)
    {
        const uint32_t sr_dis_mv = (regulator_mode == REGULATOR_MODE_BOOST)
                                       ? ((v_out_mv > v_in_mv) ? (v_out_mv - v_in_mv) : 0u)
                                       : v_out_mv;
        if (sr_dis_mv >= 500u)
        {
            const uint32_t start_ns = BOOTSTRAP_REFRESH_NS + DCM_REFRESH_DEADTIME_NS;
            const uint32_t end_ns   = start_ns + t_on_ns;
            const uint32_t t_dis_ns = (uint32_t)((float)t_on_ns * (float)chg_mv / (float)sr_dis_mv);
            uint32_t off_ns = end_ns + (uint32_t)(((uint64_t)t_dis_ns * SR_END_FRACTION_PCT * blend) /
                                                  (100u * SR_BLEND_FULL));
            off_ns = (off_ns > end_ns + SR_END_MARGIN_NS) ? (off_ns - SR_END_MARGIN_NS) : 0u;
            const uint32_t latest_ns = sw_period_ns - 2u * SR_DEADTIME_NS;
            if (off_ns > latest_ns) { off_ns = latest_ns; }
            const uint32_t on_ns = end_ns + SR_DEADTIME_NS;
            if (off_ns >= on_ns + SR_MIN_WINDOW_NS)
            {
                sr_on_ns  = on_ns;
                sr_off_ns = off_ns;
            }
        }
    }
    const uint32_t sr_on  = sr_off_ns ? HRTIM_NS_TO_TICKS_RT(sr_on_ns)  : HRTIM_CMP_PARKED;
    const uint32_t sr_off = sr_off_ns ? HRTIM_NS_TO_TICKS_RT(sr_off_ns) : HRTIM_CMP_PARKED;
    regulator_sr_on_ns  = (uint16_t)sr_on_ns;
    regulator_sr_off_ns = (uint16_t)sr_off_ns;

    if (!regulator_ccm_active && !ccm_exit_now && !buck_q3_hold_on &&
        regulator_mode == REGULATOR_MODE_BUCK && (regulator_sr_enable != 0u) != buck_phase2_on)
    {
        buck_phase2_on = (regulator_sr_enable != 0u);
        if (buck_phase2_on) { HRTIM1->sCommonRegs.OENR  = HRTIM_OUTPUT_TB2 | (regulator_pulses_skipped ? 0u : HRTIM_OUTPUT_TB1); }
        else                { HRTIM1->sCommonRegs.ODISR = HRTIM_OUTPUT_TB1 | HRTIM_OUTPUT_TB2; }
    }

    /* One consistent set of edges per period: hold the preload transfers of
     * Timers A-D while writing, release together. */
    HRTIM1->sCommonRegs.CR1 |= HRTIM_TIMER_ABCD_UDIS;
    if (regulator_ccm_active)
    {
        /* --- 6c. Buck forced CCM (buck_ccm.h): Q1 from the duty law, Q2 its
         * complement through the period boundary, Q3 held, Q4 refreshing
         * once per Timer B period.  Timer D is not used. --- */
        /* Stored (as lim_g in 5d): only ki is live; the rest are constants or 0. */
        static BuckCcmGains g = {
            .kp = CCM_KP_DEFAULT,
            .u_min_v = (float)CCM_U_MIN_MV * 1e-3f, .u_max_v = (float)CCM_U_MAX_MV * 1e-3f,
            .dt_s = 1.0f / (float)PID_EXECUTION_RATE_HZ,
        };
        g.ki = regulator_ccm_ki;
        /* the limit's reference (step 5d) */
        ccm_state.v_cmd_v  = ilim_state.v_cmd_v;
        ccm_state.v_lim_v  = ilim_state.v_lim_v;
        ccm_state.limiting = ilim_state.limiting;
        ccm_state.ramp     = ilim_state.ramp;
        /* Battery load: never a duty that would pull current out of the pack.
         * The floor is the pack as read at START, not V_out: V_out = V_pack
         * + I R follows the current, and a floor there held a CCM entry
         * overshoot until SW_OCP (bench 2026-11-09 section 9). */
        ccm_state.v_floor_v = BATTERY ? (float)regulator_battery_pack_mv * 1e-3f : 0.0f;
        if (ccm_blind_end_now)
        {
            buck_ccm_blind_end(&ccm_state, &g, &ccm_cfg,
                               regulator_ccm_kind == CCM_KIND_BOOST || regulator_ccm_kind == CCM_KIND_BAND,
                               (float)v_out_mv * 1e-3f);
        }
        if (regulator_ccm_kind == CCM_KIND_BOOST || regulator_ccm_kind == CCM_KIND_BAND)
        {
            (void)boost_ccm_update(&ccm_state, &g, &ccm_cfg, (float)v_out_mv * 1e-3f, (float)v_in_mv * 1e-3f);
            BoostCcmTiming t;
            boost_ccm_timing_ticks(&ccm_cfg, ccm_state.t_on_ticks, &t);
            hrtim_write_boost_ccm_timing(&t);
            regulator_on_time_ns = (uint16_t)t.t_on_ns;
        }
        else
        {
            if (pcmc_ccm_run)
            {
                if (pcmc_de) { peak_mode_de_cycle(&ccm_cfg, i_cmd_ma, v_in_mv, v_out_mv, pcmc_de_skip, &pcmc_cmd); }
                else         { peak_mode_tracked_cycle(&ccm_cfg, i_cmd_ma, v_in_mv, v_out_mv, &pcmc_cmd); }
            }
            else
            {
            /* the duty law: COMP1 back to the protection level only, no Timer B CMP1 in Q1's reset */
            if (!ccm_enter_now) { pcmc_de_dcm_ton_ns = 0u; }   /* mode 3 would seed from a DCM long gone */
            HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_A].RSTx1R = HRTIM_OUTPUTRESET_EEV_4 | HRTIM_RST1R_CMP2;
            (void)buck_ccm_update(&ccm_state, &g, &ccm_cfg, (float)v_out_mv * 1e-3f, (float)v_in_mv * 1e-3f);
            BuckCcmTiming t;
            buck_ccm_timing_ticks(&ccm_cfg, ccm_state.t_on_ticks, &t);   /* 184 ps steps */
            if (ccm_buck_legs)
            {
                /* band -> buck (5b): buck's Timer A / B sources and DCM compares first, then the buck edges
                 * below overwrite the compares; one preloaded set under the hold (above) */
                hrtim_apply_buck_mode_static_leg();
                HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_B].CMP1xR = TB_CMP1_DCM;
            }
            if (ccm_enter_now && regulator_ccm_handover && !pcmc_only)
            {
                /* Handover (buck_ccm.h): the first period moves L1 from DCM's
                 * 0 A to the steady valley; step 6's release then writes t. */
                const float l_h  = (float)INDUCTOR_VALUE_NH * 1e-9f;
                const float iv_a = buck_ccm_boundary_a(&ccm_cfg, &t, (float)regulator_ccm_i_avg_ma * 1e-3f,
                                                       (float)v_out_mv * 1e-3f, (float)CCM_HANDOVER_VFW_MV * 1e-3f, l_h);
                const int32_t d  = buck_ccm_handover_ticks(iv_a, (float)v_in_mv * 1e-3f, l_h);
                const int32_t t1 = (int32_t)ccm_state.t_on_ticks + d;
                BuckCcmTiming tp;
                buck_ccm_timing_ticks(&ccm_cfg, (t1 > 0) ? (uint32_t)t1 : 0u, &tp);   /* clamped to [min, max] on */
                hrtim_write_ccm_timing(&tp);
                ccm_entry_steady = t;
                ccm_entry_pending = true;
                regulator_ccm_entry_iv_ma = (int16_t)(iv_a * 1e3f);
                regulator_ccm_entry_dt_ns = (int16_t)((int32_t)tp.t_on_ns - (int32_t)t.t_on_ns);
            }
            else
            {
                hrtim_write_ccm_timing(&t);
            }
            regulator_on_time_ns = (uint16_t)t.t_on_ns;
            }   /* the duty law */
        }
        regulator_ccm_u_mv   = ccm_state.u_v * 1e3f;
        if (!pcmc_ccm_run) { ilim_state.clamp = ccm_state.clamp; }   /* peak mode: the PID's (step 5) */
        /* Learned once settled at a fixed setpoint, not limiting (the duty law only). */
        if (!pcmc_ccm_run && ccm_dwell >= CCM_ENTRY_GRACE && !ccm_state.limiting && ccm_state.clamp == 0 &&
            effective_setpoint_mv == target_voltage_mv)
        {
            CcmULearned *ul = &ccm_u_learned[ccm_u_band(effective_setpoint_mv)];
            ul->u_v       = ccm_state.u_v;
            ul->v_ref_v   = (float)effective_setpoint_mv * 1e-3f;
            ul->period_ns = ccm_cfg.period_ns;
            ul->kind      = regulator_ccm_kind;
        }
        if (ccm_state.clamp > 0) { if (ccm_clamp_cycles < 0xFFFFu) { ccm_clamp_cycles++; } }
        else                     { ccm_clamp_cycles = 0u; }
        regulator_sr_on_ns   = 0u;
        regulator_sr_off_ns  = 0u;
        trace_at_limit       = pcmc_ccm_run ? (ilim_state.clamp > 0) : (ccm_state.clamp > 0);
    }
    else
    {
    if (ccm_exit_now && ccm_exit_handover)
    {
        /* Handover (buck_ccm.h): one more CCM period whose on-time takes L1
         * from the valley to 0 A at the boundary, where DCM's first pulse
         * starts. */
        const float l_h  = (float)INDUCTOR_VALUE_NH * 1e-9f;
        BuckCcmTiming tl;
        buck_ccm_timing_ticks(&ccm_cfg, ccm_state.t_on_ticks, &tl);
        const float iv_a = buck_ccm_boundary_a(&ccm_cfg, &tl, (float)regulator_ccm_i_avg_ma * 1e-3f,
                                               (float)v_out_mv * 1e-3f, (float)CCM_HANDOVER_VFW_MV * 1e-3f, l_h);
        const int32_t t1 = (int32_t)ccm_state.t_on_ticks + buck_ccm_handover_ticks(-iv_a, (float)v_in_mv * 1e-3f, l_h);
        BuckCcmTiming tx;
        buck_ccm_timing_ticks(&ccm_cfg, (t1 > 0) ? (uint32_t)t1 : 0u, &tx);
        hrtim_write_ccm_timing(&tx);
        (void)hrtim_release_one_period();
        regulator_ccm_exit_iv_ma = (int16_t)(iv_a * 1e3f);
        regulator_ccm_exit_dt_ns = (int16_t)((int32_t)tx.t_on_ns - (int32_t)tl.t_on_ns);
    }
    if (ccm_exit_now)
    {
        /* Back to the mode's DCM legs (Timer A CMP3, Timer B period and
         * sources); the writes below then set this cycle's DCM edges. */
        if (regulator_mode == REGULATOR_MODE_BUCK)            { hrtim_apply_buck_mode_static_leg(); }
        else if (regulator_mode == REGULATOR_MODE_BUCK_BOOST) { hrtim_apply_buck_boost_legs(); }
        else                                                  { hrtim_apply_boost_mode_static_leg(); }
        HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_B].CMP1xR = TB_CMP1_DCM;   /* band CCM moves it */
    }
    /* The synchronized ADC scan, clear of the pulse's edges and of the ring
     * after the discharge (2026-10-23: at the period's end it caught the
     * discharge and the ring at 20 V / 200 kHz, the currents read 2.5x, and
     * at 400 kHz the 5 V start latched SW_OVP).  Quiet intervals: the pulse
     * after its blanking, and from the predicted end of the discharge
     * (t_on x charge / discharge voltage, the DCM model's) plus
     * ADC_SYNC_RING_NS to the period's end. */
    {
        const uint32_t ps   = DCM_PULSE_START_TICKS + HRTIM_BLANKING_TICKS_BUCK;
        const uint32_t tdis = (uint32_t)((float)t_on_ns * chg_v / dis_v);
        const uint32_t zq   = cmp2 + HRTIM_NS_TO_TICKS_RT(tdis + ADC_SYNC_RING_NS);
        HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_C].CMP4xR =
            adc_sync_place(sw_period_ticks, ps, cmp2, zq, sw_period_ticks);
    }
    if (regulator_mode != REGULATOR_MODE_BOOST)
    {
        HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_A].CMP2xR = cmp2_hw;
        /* Q2 rectifier (buck, buck-boost) */
        HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_C].CMP2xR = sr_on;
        HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_C].CMP3xR = sr_off;
    }
    else
    {
        HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_C].CMP2xR = HRTIM_CMP_PARKED;
        HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_C].CMP3xR = HRTIM_CMP_PARKED;
    }
    if (regulator_mode != REGULATOR_MODE_BUCK)
    {
        HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_B].CMP2xR = cmp2_hw;
        /* Q3 rectifier (boost, buck-boost) */
        HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_D].CMP3xR = sr_on;
        HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_D].CMP4xR = sr_off;
    }
    else
    {
        /* Buck: Q3 carries the current from the pulse start to the
         * rectifier's end; no window, Q3 stays off (body diode). */
        /* Its start fades with the blend from the rectifier's start back
         * to the pulse start (Q3's drop also leaves the charge path). */
        const uint32_t q3_on = sr_off_ns
            ? sr_on - (uint32_t)(((uint64_t)(sr_on - DCM_PULSE_START_TICKS) * blend) / SR_BLEND_FULL)
            : HRTIM_CMP_PARKED;
        HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_D].CMP3xR = q3_on;
        HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_D].CMP4xR = sr_off;
    }
    buck_q3_hold_step();
    }   /* DCM */
    /* (an entry's handover releases its own, below) */
    if (!ccm_entry_pending) { HRTIM1->sCommonRegs.CR1 &= ~HRTIM_TIMER_ABCD_UDIS; }

    /* CCM drives both legs; on leaving, buck's phase 2 follows the
     * rectifier switch again.  The registers above land at the next
     * roll-over, the enables now: for that part of a period Timer B runs its
     * old sources (buck_ccm.h). */
    if (ccm_enter_now)
    {
        HRTIM1->sCommonRegs.OENR = HRTIM_OUTPUT_TA1 | HRTIM_OUTPUT_TA2 | HRTIM_OUTPUT_TB1 | HRTIM_OUTPUT_TB2;
        buck_phase2_on = true;
    }
    if (ccm_entry_pending)
    {
        /* The handover's first period is in the preload (update still
         * held): one period of it, then the steady edges. */
        (void)hrtim_release_one_period();
        hrtim_write_ccm_timing(&ccm_entry_steady);
        HRTIM1->sCommonRegs.CR1 &= ~HRTIM_TIMER_ABCD_UDIS;
        ccm_entry_pending = false;
    }
    if (ccm_exit_now && regulator_mode == REGULATOR_MODE_BUCK)
    {
        buck_phase2_on = (regulator_sr_enable != 0u);
        if (!buck_phase2_on)
        {
            /* Handover: Q3 carries the last CCM period to 0 A, so its
             * output goes off once DCM's edges have taken over. */
            if (ccm_exit_handover) { hrtim_wait_timer_a_update(); }
            HRTIM1->sCommonRegs.ODISR = HRTIM_OUTPUT_TB1 | HRTIM_OUTPUT_TB2;
        }
    }

    /* The peak-current comparator (COMP1 -> EEV4) is a protection backstop
     * only, PEAK_PROTECT_PCT above the mode's peak limit: the on-time ends
     * every pulse.  With the threshold at the command (until 2026-10-12)
     * it cut Q1 at the end of its 100 ns blanking while Q4 ran to CMP2, and
     * buck-boost pulses came out at about 100 ns.                         */
    uint32_t dac_counts = (regulator_mode == REGULATOR_MODE_BUCK_BOOST) ? PEAK_PROTECT_COUNTS_BB
                        : (regulator_mode == REGULATOR_MODE_BOOST)      ? PEAK_PROTECT_COUNTS_BOOST
                                                                        : PEAK_PROTECT_COUNTS;
    /* In CCM, regulator_ccm_peak_ma (CCM_PEAK_MA_DEFAULT) may bound L1 per
     * period, never above the backstop. */
    if (regulator_ccm_active && regulator_ccm_peak_ma != 0u)
    {
        const uint32_t c = IL_MA_TO_DAC_COUNTS(regulator_ccm_peak_ma);
        if (c < dac_counts) { dac_counts = c; }
    }
    /* DCM peak current mode (6a): the pulse's own threshold. */
    if (regulator_pcmc_active && pcmc_dac < dac_counts) { dac_counts = pcmc_dac; }
    /* Buck CCM peak current mode (6c): the sawtooth from the command; its
     * level at the trip is clamped there (PEAK_PROTECT_MAX_MA or
     * regulator_ccm_peak_ma), the ramp's start sits above it. */
    uint32_t dac_step = 0u;
    if (pcmc_ccm_run) { dac_counts = pcmc_cmd.reset_counts; dac_step = pcmc_cmd.step_12p4; }
    regulator_pcmc_dac_counts = (uint16_t)dac_counts;
    regulator_pcmc_ccm_active = pcmc_ccm_run ? 1u : 0u;
    if (!pcmc_ccm_run) { timer_a_eev4_filter(EEV4_FLTR_TA_CMP1); }
    pcmc_ccm_was = pcmc_ccm_run;
    /* DAC3 CH1 sawtooth: taken at Timer E's next roll-over, the same period
     * boundary as the Timer A/B compares above. */
    slope_comp_set_ramp(dac_counts, dac_step);
    if (!regulator_hx_frozen)
    {
        const HRTIM_Timerx_TypeDef *hta = &HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_A];
        const HRTIM_Timerx_TypeDef *htb = &HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_B];
        const HRTIM_Timerx_TypeDef *htc = &HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_C];
        const uint32_t path = !regulator_ccm_active ? 0u : !pcmc_ccm_run ? 1u : pcmc_de ? 2u : 3u;
        volatile uint32_t *h = regulator_hx[regulator_hx_index];
        h[0] = path | (regulator_ccm_active ? 4u : 0u) | (ccm_enter_now ? 8u : 0u) | (ccm_exit_now ? 16u : 0u) |
               (pcmc_de_skip ? 256u : 0u) | hx_m3_flags | (uwTick << 16);
        h[1] = (v_out_mv & 0xFFFFu) | (v_in_mv << 16);
        h[2] = (hta->CMP4xR & 0xFFFFu) | (hta->CMP2xR << 16);
        h[3] = (htc->CMP2xR & 0xFFFFu) | (htc->CMP3xR << 16);
        h[4] = hta->RSTx1R;
        h[5] = (dac_counts & 0xFFFFu) | (dac_step << 16);
        h[6] = ((uint32_t)(int32_t)i_cmd_ma & 0xFFFFu) | ((uint32_t)regulator_ccm_i_avg_ma << 16);
        h[7] = (htc->CMP4xR & 0xFFFFu) | ((pcmc_ccm_cpt_ring[0] & 0xFFFFu) << 16);
        h[8] = (HRTIM1->sCommonRegs.OENR & 0xFFFFu) | (htb->PERxR << 16);
        regulator_hx_index = (regulator_hx_index + 1u) % REGULATOR_HX_LEN;
        if (pcmc_ccm_run && !hx_pk_was && regulator_hx_freeze_after != 0u && hx_countdown == 0u)
        {
            hx_countdown = regulator_hx_freeze_after;
        }
        if (hx_countdown != 0u && --hx_countdown == 0u) { regulator_hx_frozen = 1u; }
    }
    hx_pk_was = pcmc_ccm_run;
    hx_m3_flags = 0u;

    /* TODO(debug): Verify slope_comp_step_counts in debugger watch.
     * Expect ~1–5 DAC counts/tick at 2 MHz with default inductor value.
     * If zero, check INDUCTOR_VALUE_UH / INDUCTOR_VALUE_UH_TENTHS in
     * regulator_config.h (§7.2, §16). */

    PCP(10);
    /* --- 7. Update telemetry --- */
    regulator_pid_output_dac_counts = (uint16_t)dac_counts;
    regulator_pid_error_mv          = (int32_t)effective_setpoint_mv - (int32_t)v_out_mv;

    /* --- 7b. Pulse-skip threshold (buck, no or light load) ---
     * The smallest charge pulse the modulator can make still moves V_out at
     * no load, so once V_out is above the setpoint the only way down is to
     * make no pulse at all.  The Timer A period ISR skips pulses whenever
     * the V_out estimate is above this threshold, PULSE_SKIP_ABOVE_MV over
     * the setpoint so that the PID, not the skip band, holds the setpoint
     * (regulator_config.h).  Refreshed here so the soft-start ramp is
     * respected.  Raw counts = mV * 4096 / the calibrated VD_MON full
     * scale.                                                               */
    {
        const uint32_t above_mv = skip_above_mv;
        uint32_t on = ((effective_setpoint_mv + above_mv)
                       * ADC_FULL_SCALE_COUNTS) / VD_MON_FULL_SCALE_MV;   /* < 70000 * 4096 */
        if (on > 0xFFEu) { on = 0xFFEu; }
        uint32_t off = (on > SKIP_HYSTERESIS_RAW) ? (on - SKIP_HYSTERESIS_RAW) : 0u;
        /* CCM over-voltage cut (CCM_OV_CUT_*): setpoint + the CCM over band, its 1x */
        uint32_t cut_mv = (effective_setpoint_mv * CCM_OVER_BAND_PCT) / 100u;
        if (cut_mv < CCM_OVER_BAND_MIN_MV) { cut_mv = CCM_OVER_BAND_MIN_MV; }
        if (cut_mv < above_mv)             { cut_mv = above_mv; }
        uint32_t cut = ((effective_setpoint_mv + cut_mv) * ADC_FULL_SCALE_COUNTS) / VD_MON_FULL_SCALE_MV;
        if (cut > 0xFFEu) { cut = 0xFFEu; }
        __disable_irq();   /* the watchdog ISR writes the window too */
        regulator_skip_raw_threshold = (uint16_t)on;
        regulator_skip_off_raw       = (uint16_t)off;
        regulator_ccm_ov_raw         = (uint16_t)cut;
        if (regulator_ccm_active)
        {
            /* no skipping in CCM; boost and buck-boost watch for the cut until it has fired */
            const bool armed = regulator_ccm_ov_cut_enable != 0u && ccm_ov_cut_mode(regulator_mode) &&
                               regulator_pulses_skipped == 0u;
            adc_monitor_awd_window(0u, armed ? cut : 0xFFFu);
        }
        else if (regulator_pulses_skipped) { adc_monitor_awd_window(off, 0xFFFu); }
        else                               { adc_monitor_awd_window(0u, on); }
        __enable_irq();
    }   /* < 70000 * 4096 */

    PCP(11);
    /* --- 8. Software safety checks (§10.2) ---
     * Checked against the slewed target (step 4a), not the soft-start ramp: on the
     * first PID cycle the ramp is one increment (200 mV at 20 V), so a
     * residual V_out of a few hundred mV tripped the relative OVP before
     * any switching happened (bench, 2026-09-27: SW_OVP with V_out 410 mV).
     * UVP is already suppressed while softstart_active.  The relative OVP
     * uses regulator_ovp_ref_mv (step 4a).                                  */
    if (!software_safety_checks_pass(v_out_mv, v_in_mv, commanded_mv,
                                      regulator_ovp_ref_mv, regulator_mode))
    {
        /* Fault entry handled inside software_safety_checks_pass */
        return;
    }

    /* --- 9. Update regulator_ready flag (§9.1) ---
     * Regulation window: ±2% of setpoint (§9.3).                          */
    if (effective_setpoint_mv > 0u)
    {
        uint32_t tolerance_mv = effective_setpoint_mv / 50u;  /* 2% */
        int32_t error = regulator_pid_error_mv;
        regulator_ready = (error >= -(int32_t)tolerance_mv &&
                           error <=  (int32_t)tolerance_mv);
    }
    else
    {
        regulator_ready = false;
    }

    PCP(12);
    /* --- 10. High-speed debug sample capture (§15.3) ---
     * Record one sample per PID cycle (20 kHz) into the circular debug buffer.
     * All fields are derived from values already computed in this ISR so there
     * is no extra ADC conversion overhead.  The buffer is readable in a live
     * debugger memory/watch window without halting the CPU.                  */
    {
        DebugSample s;
        s.v_out_mv      = v_out_mv;
        s.v_in_mv       = adc_measurements.v_in_mv;   /* newest ADC2 result, not the median */
        s.i_inductor_ma = (uint32_t)adc_measurements.i_inductor_ma;
        s.i_out_ma      = (uint32_t)adc_measurements.i_out_ma;
        s.dac_counts    = (uint16_t)dac_counts;
        s.error_mv      = regulator_pid_error_mv;
        s.state         = (uint8_t)regulator_state;
        s.mode          = (uint8_t)regulator_mode;
        debug_log_record(&s);
    }

    /* --- 10b. Regulator trace (regulator.h, mailbox TRACE_ARM) --- */
    trace_record(v_out_mv);
    PCP_END();
    cyc_record(regulator_cyc_pid, DWT->CYCCNT - cyc0);
}

/* =========================================================================
 * Internal helper implementations
 * =========================================================================*/

/**
 * hrtim_configure_fault_levels_and_enable — Configure HRTIM fault response.
 *
 * CubeMX sets FaultLevel = NONE for all outputs and FaultEnable = NONE for
 * all timers.  We must correct both to ensure the HRTIM forces all FETs off
 * when FLT1 or FLT2 asserts (§10.1, §5.5).
 *
 * Approach:
 *   a) Reconfigure all four outputs via HAL with FaultLevel = INACTIVE.
 *   b) Enable FLT1 and FLT2 on Timer A and Timer B via direct register bits.
 */
static void hrtim_configure_fault_levels_and_enable(void)
{
    HRTIM_OutputCfgTypeDef output_cfg;
    memset(&output_cfg, 0, sizeof(output_cfg));

    output_cfg.Polarity              = HRTIM_OUTPUTPOLARITY_HIGH;
    output_cfg.IdleMode              = HRTIM_OUTPUTIDLEMODE_NONE;
    output_cfg.IdleLevel             = HRTIM_OUTPUTIDLELEVEL_INACTIVE;
    output_cfg.FaultLevel            = HRTIM_OUTPUTFAULTLEVEL_INACTIVE;
    output_cfg.ChopperModeEnable     = HRTIM_OUTPUTCHOPPERMODE_DISABLED;
    output_cfg.BurstModeEntryDelayed = HRTIM_OUTPUTBURSTMODEENTRY_REGULAR;

    /* Timer A Output 1 (CHA1): buck switching high-side
     * Set = Period reset, Reset = EEV4 | CMP2 (CMP2=backstop, matching IOC) */
    output_cfg.SetSource   = HRTIM_OUTPUTSET_TIMPER;
    output_cfg.ResetSource = HRTIM_OUTPUTRESET_EEV_4 | HRTIM_OUTPUTRESET_TIMCMP2;
    HAL_HRTIM_WaveformOutputConfig(&hhrtim1, HRTIM_TIMERINDEX_TIMER_A,
                                    HRTIM_OUTPUT_TA1, &output_cfg);

    /* Timer A Output 2 (CHA2): complementary low-side, no own Set/Reset */
    output_cfg.SetSource   = HRTIM_OUTPUTSET_NONE;
    output_cfg.ResetSource = HRTIM_OUTPUTRESET_NONE;
    HAL_HRTIM_WaveformOutputConfig(&hhrtim1, HRTIM_TIMERINDEX_TIMER_A,
                                    HRTIM_OUTPUT_TA2, &output_cfg);

    /* Timer B Output 1 (CHB1): boost switching high-side
     * Set = EEV4 | CMP2 (CMP2=backstop, matching IOC), Reset = Period      */
    output_cfg.SetSource   = HRTIM_OUTPUTSET_EEV_4 | HRTIM_OUTPUTSET_TIMCMP2;
    output_cfg.ResetSource = HRTIM_OUTPUTRESET_TIMPER;
    HAL_HRTIM_WaveformOutputConfig(&hhrtim1, HRTIM_TIMERINDEX_TIMER_B,
                                    HRTIM_OUTPUT_TB1, &output_cfg);

    /* Timer B Output 2 (CHB2): complementary low-side */
    output_cfg.SetSource   = HRTIM_OUTPUTSET_NONE;
    output_cfg.ResetSource = HRTIM_OUTPUTRESET_NONE;
    HAL_HRTIM_WaveformOutputConfig(&hhrtim1, HRTIM_TIMERINDEX_TIMER_B,
                                    HRTIM_OUTPUT_TB2, &output_cfg);

    /* Enable FLT1 and FLT2 response on Timer A and Timer B: HRTIM_TIMxFLTR
     * FLT1EN/FLT2EN (RM0440 28.5.x).  Until 2026-10-20 these were ORed into
     * TIMxCR bits 20 and 21, which are TBU and TCU (register update on
     * Timer B / C updates): FLTAR and FLTBR read 0 on the bench, so the
     * HRTIM never forced the outputs off on its own; the fault interrupt
     * (FLTINR1 has both inputs enabled) did it in software.  Written while
     * the timers are stopped (regulator_init, before hrtim_start_timers).  */
    HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_A].FLTxR |= HRTIM_FLTR_FLT1EN | HRTIM_FLTR_FLT2EN;
    HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_B].FLTxR |= HRTIM_FLTR_FLT1EN | HRTIM_FLTR_FLT2EN;

    /* Digital filter on both fault inputs: fFLTS/16, N = 8 (FLTxF 1100),
     * 0.75 us at 170 MHz.  VS_GOOD and IS_GOOD are slow status lines
     * (open drain, 100 kohm pull-ups) beside the switch nodes; the ADM1270
     * protects in analog on its own.  2026-10-20: HW_FLT1 latched in the
     * same millisecond as a buck (CCM) -> buck-boost handover with VS_GOOD
     * reading high again afterwards.  FLTxF is written with FLTxE clear. */
    {
        uint32_t r = HRTIM1->sCommonRegs.FLTINR1;
        const uint32_t en = r & (HRTIM_FLTINR1_FLT1E | HRTIM_FLTINR1_FLT2E);
        r &= ~(HRTIM_FLTINR1_FLT1E | HRTIM_FLTINR1_FLT2E);
        HRTIM1->sCommonRegs.FLTINR1 = r;
        r &= ~(HRTIM_FLTINR1_FLT1F | HRTIM_FLTINR1_FLT2F);
        r |= (0xCu << HRTIM_FLTINR1_FLT1F_Pos) | (0xCu << HRTIM_FLTINR1_FLT2F_Pos);
        HRTIM1->sCommonRegs.FLTINR1 = r;
        HRTIM1->sCommonRegs.FLTINR1 = r | en;
    }
}

/**
 * hrtim_configure_compare_registers — Set CMP1/CMP2/CMP3 for all timers (§10.3).
 *
 * CMP1: blanking window end — EEV4 (COMP1 output) is masked from the period
 *       reset until CMP1 fires, per HRTIM_TIMEEVFLT_BLANKINGCMP1 configured
 *       in the IOC.  Timer A (buck active) uses HRTIM_BLANKING_TICKS_BUCK;
 *       Timer B (boost active) uses HRTIM_BLANKING_TICKS_BOOST.
 *
 * CMP2: hardware backstop — ends the charge phase if COMP1 has not fired by
 *       MAX_ON_TIME_COUNTS.  Added as Reset source for TA1 (buck) and Set
 *       source for TB1 (boost) in hrtim_configure_fault_levels_and_enable().
 *
 * CMP3: bootstrap refresh end — the static leg output returns HIGH after the
 *       BOOTSTRAP_REFRESH_TICKS LOW pulse at each period reset.  Set as the
 *       SET source for the static leg output in hrtim_apply_*_mode_static_leg().
 */
static void hrtim_configure_compare_registers(void)
{
    /* CMP1: blanking window end per timer's active switching role.
     * Timer A is the active leg in BUCK; Timer B is the active leg in BOOST.
     * Both CMP1xR values are written so the blanking is correct regardless
     * of which timer is active at any given time.                           */
    /* Period from regulator_config.h (HRTIM_SWITCHING_FREQ_HZ).  The IOC/MX
     * init leaves the CubeMX default 0xFFDF (83 kHz at MUL32), which also made
     * the CMP2 backstop (computed for this period) a 35 % limit instead of
     * MAX_DUTY_CYCLE_PCT.  Timers are not started yet, so the active
     * register takes the value directly.                                    */
    HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_A].PERxR = HRTIM_PERIOD_COUNTS;
    HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_B].PERxR = HRTIM_PERIOD_COUNTS;

    HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_A].CMP1xR = HRTIM_BLANKING_TICKS_BUCK;
    HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_B].CMP1xR = HRTIM_BLANKING_TICKS_BOOST;

    /* CMP2: hardware backstop — MAX_ON_TIME_COUNTS on both timers.
     * The backstop fires as Reset (buck, TA1) or Set (boost, TB1) per the
     * sources set in hrtim_configure_fault_levels_and_enable().             */
    HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_A].CMP2xR = MAX_ON_TIME_COUNTS;
    HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_B].CMP2xR = MAX_ON_TIME_COUNTS;

    /* CMP3: bootstrap refresh end — BOOTSTRAP_REFRESH_TICKS on both timers.
     * The mode functions configure SETx1R = TIMCMP3 for the static leg so
     * the output rises after the brief bootstrap LOW pulse at period reset.  */
    HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_A].CMP3xR = BOOTSTRAP_REFRESH_TICKS;
    HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_B].CMP3xR = BOOTSTRAP_REFRESH_TICKS;

#if !SYNC_RECT_ENABLED
    /* Timer A without synchronous rectification (regulator_config.h,
     * SYNC_RECT_ENABLED): the two outputs are programmed separately, so
     * dead-time insertion, which makes TA2 the complement of TA1 (forced
     * continuous conduction), is switched off for this timer before its
     * counter starts.  TA2 (Q2) is high from the period reset to CMP3: the
     * bootstrap refresh pulse, the same 200 ns Timer B gives Q4.  TA1 (Q1)
     * is set at CMP4, DCM_REFRESH_DEADTIME_NS after Q2 turns off; the
     * blanking end (CMP1) and the backstop (CMP2) move with it.  The mode
     * functions below set TA1's sources.                                   */
    HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_A].OUTxR &= ~HRTIM_OUTR_DTEN;
    HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_A].CMP4xR = DCM_PULSE_START_TICKS;
    HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_A].CMP1xR =
        DCM_PULSE_START_TICKS + HRTIM_BLANKING_TICKS_BUCK;
    HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_A].CMP2xR =
        DCM_PULSE_START_TICKS + MAX_ON_TIME_COUNTS;
    HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_A].SETx2R = HRTIM_OUTPUTSET_TIMPER;
    /* Timer B, the boost pulse leg, gets the same window: Q4 (TB2, the
     * dead-time complement of TB1) is on from CMP4 to CMP2, after the Q2
     * refresh on the input leg has ended and Q1 is on again.  In run 31
     * (2026-09-28) the boost pulse started at the period reset, inside the
     * Q2 refresh, so both ends of L1 sat at 0 V for the first 250 ns of
     * every pulse and a 200 ns command charged nothing.                  */
    HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_B].CMP4xR = DCM_PULSE_START_TICKS;
    HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_B].CMP1xR =
        DCM_PULSE_START_TICKS + HRTIM_BLANKING_TICKS_BOOST;
    HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_B].CMP2xR =
        DCM_PULSE_START_TICKS + MAX_ON_TIME_COUNTS;
    HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_A].RSTx2R = HRTIM_OUTPUTRESET_TIMCMP3;
#endif

    /* Dead time between TB1 (Q3) and TB2 (Q4): PHASE2_DEADTIME_NS on both
     * edges, prescaler unchanged (tDTG = tHRTIM / 8).  Used by bench PWM
     * only since 2026-10-15: the dead-time generator makes TB2 the
     * complement of TB1, and the rectifier must end mid-period, so the
     * regulator programs TB2 (Q4) from its own sources and keeps the dead
     * times as compare spacing (SR_DEADTIME_NS, DCM_REFRESH_DEADTIME_NS). */
    {
        uint32_t dt = HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_B].DTxR;
        dt &= ~(HRTIM_DTR_DTR_Msk | HRTIM_DTR_DTF_Msk);
        dt |= (PHASE2_DEADTIME_TICKS << HRTIM_DTR_DTR_Pos) | (PHASE2_DEADTIME_TICKS << HRTIM_DTR_DTF_Pos);
        HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_B].DTxR = dt;
    }
    HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_B].OUTxR &= ~HRTIM_OUTR_DTEN;

    /* Timers C and D: counters for the rectifier edges (see "Predictive
     * synchronous rectification"), Timer A's prescaler and period,
     * continuous, compares parked. */
    {
        const uint32_t psc = HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_A].TIMxCR & HRTIM_TIMCR_CK_PSC;
        const uint32_t idx[2] = { HRTIM_TIMERINDEX_TIMER_C, HRTIM_TIMERINDEX_TIMER_D };
        for (uint32_t k = 0u; k < 2u; k++)
        {
            HRTIM_Timerx_TypeDef *t = &HRTIM1->sTimerxRegs[idx[k]];
            t->TIMxCR = psc | HRTIM_TIMCR_CONT;
            t->PERxR  = HRTIM_PERIOD_COUNTS;
            t->REPxR  = 0u;
        }
    }
    hrtim_park_sr();

    /* Preload on A-D, transferred at each period roll-over (TRSTU). */
    {
        const uint32_t idx[4] = { HRTIM_TIMERINDEX_TIMER_A, HRTIM_TIMERINDEX_TIMER_B,
                                  HRTIM_TIMERINDEX_TIMER_C, HRTIM_TIMERINDEX_TIMER_D };
        for (uint32_t k = 0u; k < 4u; k++)
        {
            HRTIM1->sTimerxRegs[idx[k]].TIMxCR |= HRTIM_TIMCR_PREEN | HRTIM_TIMCR_TRSTU;
        }
    }
    hrtim_update_now();
}

/**
 * hrtim_enable_period_and_fault_interrupts — Enable HRTIM interrupts.
 *
 * Timer A repetition interrupt → DAC Y-intercept reload at each period (§7.6).
 * Fault interrupt → hardware fault handling (§10.1).
 *
 * Both at NVIC priority NVIC_PRIORITY_HRTIM (1).
 */
static void hrtim_enable_period_and_fault_interrupts(void)
{
    /* No Timer A period interrupt since 2026-09-28 evening: pulse skipping
     * is the ADC1 analog watchdog (top of file), at the same priority.     */
    HAL_NVIC_SetPriority(ADC1_2_IRQn, NVIC_PRIORITY_HRTIM, 0u);
    HAL_NVIC_EnableIRQ(ADC1_2_IRQn);

    /* Route the HRTIM fault interrupt.  FLT1/FLT2 sources stay disarmed
     * here: VS_GOOD is low whenever INPUT_EN is off, so they are armed by
     * regulator_start() only once VS is up (hrtim_fault_irq_rearm).         */
    HAL_NVIC_SetPriority(HRTIM1_FLT_IRQn, NVIC_PRIORITY_HRTIM, 0u);
    HAL_NVIC_EnableIRQ(HRTIM1_FLT_IRQn);
}

/**
 * hrtim_fault_irq_disarm — Mask FLT1/FLT2 interrupts and drop any pending one.
 *
 * Called from the fault ISR.  Leaves the fault flags set in HRTIM ISR so the
 * cause stays visible to a debugger until the fault is cleared.
 */
static void hrtim_fault_irq_disarm(void)
{
    __HAL_HRTIM_DISABLE_IT(&hhrtim1, HRTIM_IT_FLT1);
    __HAL_HRTIM_DISABLE_IT(&hhrtim1, HRTIM_IT_FLT2);
    NVIC_ClearPendingIRQ(HRTIM1_FLT_IRQn);
}

/**
 * hrtim_fault_irq_rearm — Clear fault flags, then unmask FLT1/FLT2 interrupts.
 *
 * Flags are cleared first so a stale flag cannot fire immediately.  If a line
 * re-asserts afterwards the ISR runs once more and disarms again.
 */
static void hrtim_fault_irq_rearm(void)
{
    HRTIM1->sCommonRegs.ICR = HRTIM_ICR_FLT1C | HRTIM_ICR_FLT2C;
    NVIC_ClearPendingIRQ(HRTIM1_FLT_IRQn);
    __HAL_HRTIM_ENABLE_IT(&hhrtim1, HRTIM_IT_FLT1);
    __HAL_HRTIM_ENABLE_IT(&hhrtim1, HRTIM_IT_FLT2);
}

/**
 * vs_good / is_good — Read the ADM1270 PWRGD / ~FAULT lines (high = good).
 */
static bool vs_good(void)
{
    return HAL_GPIO_ReadPin(PIN_VS_GOOD_PORT, PIN_VS_GOOD_PIN) == GPIO_PIN_SET;
}

static bool is_good(void)
{
    return HAL_GPIO_ReadPin(PIN_IS_GOOD_PORT, PIN_IS_GOOD_PIN) == GPIO_PIN_SET;
}

/**
 * input_path_power_up — Assert INPUT_EN and wait for the ADM1270 to bring
 * VS up.  Task context only (polls with HAL_Delay).
 *
 * @param failure  Set to REGULATOR_FAULT_HW_FLT2 if the ADM1270 tripped on
 *                 over-current, else REGULATOR_FAULT_HW_FLT1 if VS_GOOD
 *                 never rose.  Untouched on success.
 * @return true when VS_GOOD and IS_GOOD are both high.  INPUT_EN is left
 *         asserted either way; the caller decides what to do with it.
 */
static bool input_path_power_up(RegulatorFaultSource *failure)
{
    HAL_GPIO_WritePin(PIN_INPUT_EN_PORT, PIN_INPUT_EN_PIN, GPIO_PIN_SET);

    uint32_t t0 = HAL_GetTick();
    while (!vs_good() && is_good() && (HAL_GetTick() - t0) < INPUT_PGOOD_TIMEOUT_MS)
    {
        HAL_Delay(1u);
    }

    if (!is_good())
    {
        *failure = REGULATOR_FAULT_HW_FLT2;
        return false;
    }
    if (!vs_good())
    {
        *failure = REGULATOR_FAULT_HW_FLT1;
        return false;
    }
    return true;
}

/**
 * hrtim_start_timers — Start HRTIM counters (outputs remain disabled).
 *
 * Both Timer A and Timer B must be running for their compare and period
 * events to fire.  Outputs are enabled separately in regulator_start().
 */
/**
 * hrtim_configure_adc_trigger — Master timer at the switching period with
 * MCMP1 at ADC_TRIGGER_TICKS, routed to HRTIM ADC trigger 1 (ADC1's regular
 * trigger in final.ioc).  Started with Timers A and B in one write
 * (hrtim_start_timers), so the trigger keeps a fixed phase in their period.
 * final.ioc keeps ADC trigger 1 on the master period (CubeMX generation
 * hangs with MASTER_CMP1 while the master compare unit is not configured
 * there, 2026-09-28); ADC1R is set to master compare 1 here.  Its
 * postscaler (HRTIM1.postscaler1) must be 0: at 0x0F, from the original
 * design, only one trigger in 16 reached the ADC (12.5 kHz, found by
 * logging the DMA advance per PID period).
 */
static void hrtim_configure_adc_trigger(void)
{
    HRTIM1->sMasterRegs.MPER   = HRTIM_PERIOD_COUNTS;
    HRTIM1->sMasterRegs.MCMP1R = ADC_TRIGGER_TICKS;
    HRTIM1->sMasterRegs.MCR    = (HRTIM1->sMasterRegs.MCR & ~HRTIM_MCR_CK_PSC) |
                                 (HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_A].TIMxCR & HRTIM_TIMCR_CK_PSC) |
                                 HRTIM_MCR_CONT;
    /* ADC trigger 1: Timer C CMP4, once per switching period (adc_monitor.h,
     * placed by adc_sync_set_trigger).  Master compare 1 until 2026-10-22. */
    HRTIM1->sCommonRegs.ADC1R  = HRTIM_ADC1R_AD1TCC4;
    /* ADC trigger 2 is unused (2026-10-20: the ADC1 injected group tried on
     * it, JEXTSEL 19, read 0-64 counts in CCM; cause never found). */
    HRTIM1->sCommonRegs.ADC2R  = 0u;
    HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_C].CMP4xR = adc_sync_dcm_trigger_ticks(HRTIM_PERIOD_COUNTS);
    HRTIM1->sCommonRegs.ADCPS1 = (HRTIM1->sCommonRegs.ADCPS1 & ~HRTIM_ADCPS1_AD2PSC) |
        (((1000000000u / PID_EXECUTION_RATE_HZ) / (uint32_t)(1000000000ull / HRTIM_SWITCHING_FREQ_HZ) - 1u)
         << HRTIM_ADCPS1_AD2PSC_Pos);
}

static void hrtim_start_timers(void)
{
    hrtim_configure_adc_trigger();
    /* Start Timer A and Timer B counters.
     * HAL_HRTIM_WaveformCounterStart_IT enables the timer with interrupts. */
    HAL_HRTIM_WaveformCounterStart_IT(&hhrtim1,
                                       HRTIM_TIMERID_MASTER |
                                       HRTIM_TIMERID_TIMER_A | HRTIM_TIMERID_TIMER_B |
                                       HRTIM_TIMERID_TIMER_C | HRTIM_TIMERID_TIMER_D |
                                       HRTIM_TIMERID_TIMER_E);
}

/**
 * hrtim_configure_timer_e — DAC3 CH1 sawtooth triggers and edge captures
 * (plans/peak-current-mode.md).  Timer E runs in lockstep with Timer A (same
 * prescaler and period, reset together by hrtim_restart_counters()), no
 * outputs.
 *   - DCDE = 1, DCDR = 0, DCDS = 0 (RM0440 §28.3.21): hrtim_dac_reset_trg5 on
 *     each roll-over loads DAC3 STRSTDATA1; hrtim_dac_step_trg5 on each CMP2
 *     match (CMP2 auto-repeats every PCMC_RAMP_STEP_TICKS) steps the ramp
 *     down by STINCDATA1.  CMP2 is not used for anything else.
 *   - CPT1 = TA1 reset (when Q1's gate command actually ended),
 *     CPT2 = EEV4 (COMP1, unblanked: the first or a later trip).
 * DCDE cannot change while the timer runs: call before hrtim_start_timers().
 */
/**
 * pcmc_ccm_capture_dma_init — Timer B CPT1 = TA1 reset (Q1's turn-off in
 * Timer B's count: period 2T in CCM peak current mode, the refresh period
 * its first half), and DMA2 channel 1 (DMAMUX1 channel 8, HRTIM1_B request
 * on CPT1) copying each capture into pcmc_ccm_cpt_ring, circular, so the
 * PID ISR finds the last two pulses whatever its phase.  No interrupt.
 */
static void pcmc_ccm_capture_dma_init(void)
{
    HRTIM_Timerx_TypeDef *tb = &HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_B];
    __HAL_RCC_DMAMUX1_CLK_ENABLE();
    __HAL_RCC_DMA2_CLK_ENABLE();
    PCMC_CPT_DMA_CH->CCR = 0u;
    PCMC_CPT_DMAMUX_CH->CCR = DMA_REQUEST_HRTIM1_B;
    PCMC_CPT_DMA_CH->CPAR  = (uint32_t)&tb->CPT1xR;
    PCMC_CPT_DMA_CH->CMAR  = (uint32_t)pcmc_ccm_cpt_ring;
    PCMC_CPT_DMA_CH->CNDTR = 2u;
    PCMC_CPT_DMA_CH->CCR   = DMA_CCR_CIRC | DMA_CCR_MINC | DMA_CCR_PSIZE_1 | DMA_CCR_MSIZE_1 | DMA_CCR_EN;
    tb->CPT1xCR   = HRTIM_CPT1CR_TA1RST;
    tb->TIMxDIER |= HRTIM_TIMDIER_CPT1DE;
}

static void hrtim_configure_timer_e(void)
{
    HRTIM_Timerx_TypeDef *ta = &HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_A];
    HRTIM_Timerx_TypeDef *te = &HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_E];
    te->TIMxCR  = (ta->TIMxCR & HRTIM_TIMCR_CK_PSC) |
                  HRTIM_TIMCR_CONT | HRTIM_TIMCR_PREEN | HRTIM_TIMCR_TRSTU;
    te->TIMxCR2 = HRTIM_TIMCR2_DCDE;
    te->PERxR   = ta->PERxR;
    te->CMP2xR  = PCMC_RAMP_STEP_TICKS;
    te->CPT1xCR = HRTIM_CPT1CR_TA1RST;
    te->CPT2xCR = HRTIM_CPT2CR_EXEV4CPT;
    te->TIMxDIER = 0u;
}

/**
 * dac3_sawtooth_init — DAC3 CH1 (COMP1 INM) as a sawtooth from Timer E:
 * reset trigger HRTIM_RST_TRG5, step trigger HRTIM_STEP_TRG5, decrement,
 * saturating at 0.  Starts at reset value 0, step 0 (COMP1 trips at any
 * current: safe).  slope_comp_set_ramp() sets the reset value and step;
 * both take effect at the next Timer E period start.
 */
static void dac3_sawtooth_init(void)
{
    DAC_ChannelConfTypeDef c = {0};
    c.DAC_HighFrequency           = DAC_HIGH_FREQUENCY_INTERFACE_MODE_AUTOMATIC;
    c.DAC_DMADoubleDataMode       = DISABLE;
    c.DAC_SignedFormat            = DISABLE;
    c.DAC_SampleAndHold           = DAC_SAMPLEANDHOLD_DISABLE;
    c.DAC_Trigger                 = DAC_TRIGGER_HRTIM_RST_TRG5;
    c.DAC_Trigger2                = DAC_TRIGGER_HRTIM_STEP_TRG5;
    c.DAC_OutputBuffer            = DAC_OUTPUTBUFFER_DISABLE;
    c.DAC_ConnectOnChipPeripheral = DAC_CHIPCONNECT_INTERNAL;
    c.DAC_UserTrimming            = DAC_TRIMMING_FACTORY;
    (void)HAL_DAC_ConfigChannel(&hdac3, &c, DAC_CHANNEL_1);
    (void)HAL_DACEx_SawtoothWaveGenerate(&hdac3, DAC_CHANNEL_1,
                                         DAC_SAWTOOTH_POLARITY_DECREMENT, 0u, 0u);
    (void)HAL_DAC_Start(&hdac3, DAC_CHANNEL_1);
}

/**
 * hrtim_apply_buck_mode_static_leg — Configure Timer B for bootstrap-refreshed
 * static HIGH operation (buck mode output-side leg).
 *
 * In buck mode Timer B (output side) must hold CHB1 HIGH, with a brief LOW
 * pulse each period to recharge the bootstrap capacitor on the Q3 gate driver
 * (§5.4 bootstrap refresh design).
 *
 * Bootstrap refresh mechanism (CMP3-based):
 *   - At each Timer B period reset: CHB1 → LOW (RST source = TIMPER)
 *   - At count = BOOTSTRAP_REFRESH_TICKS (~200 ns): CHB1 → HIGH (SET source = CMP3)
 *   - CHB1 stays HIGH for the rest of the period (~4.8 µs at 200 kHz)
 *   CMP3xR is pre-programmed in hrtim_configure_compare_registers().
 *
 * Also restores Timer A (input side) to its switching configuration
 * (Set=TIMPER, Reset=EEV4|CMP2) after a potential boost-mode overwrite.
 *
 * During the 200 ns refresh pulse:
 *   Q1 (CHA1) is ON (Timer A just started its charge phase at the same period
 *   reset), Q3 (CHB1) is OFF, and Q4 (CHB2, complementary) is ON.  Current
 *   path: V_in → Q1 → L → Q4 → GND; output capacitor supplies the load.
 *   Effective duty-cycle reduction ≈ BOOTSTRAP_REFRESH_TICKS/HRTIM_PERIOD_COUNTS
 *   ≈ 4 %.  Monitor output ripple during bring-up and adjust if needed.
 */
static void hrtim_apply_buck_mode_static_leg(void)
{
    /* Restore Timer A (input side) switching configuration.
     * When transitioning from boost mode, Timer A's SET/RST were overwritten
     * for the bootstrap static leg.  Restore to buck switching sources.     */
#if SYNC_RECT_ENABLED
    HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_A].SETx1R =
        HRTIM_OUTPUTSET_TIMPER;
#else
    /* The charge pulse starts at CMP4, after the Q2 bootstrap refresh pulse
     * (hrtim_configure_compare_registers); CMP2 is the backstop again after
     * boost mode used it as the pre-refresh turn-off.                      */
    HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_A].CMP2xR =
        DCM_PULSE_START_TICKS + MAX_ON_TIME_COUNTS;
    HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_A].SETx1R =
        HRTIM_OUTPUTSET_TIMCMP4;
#endif
    HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_A].RSTx1R =
        HRTIM_OUTPUTRESET_EEV_4 | HRTIM_RST1R_CMP2;
    HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_A].CMP1xR =
        DCM_PULSE_START_TICKS + HRTIM_BLANKING_TICKS_BUCK;

    /* TA2 (Q2): bootstrap refresh from the period start to CMP3, and the
     * rectifier window (Timer C CMP2 on, CMP3 off).  CCM moves CMP3 to one
     * dead time before Q1 (step 6c); this is the DCM value. */
    HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_A].CMP3xR = BOOTSTRAP_REFRESH_TICKS;
    HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_A].CMP4xR = DCM_PULSE_START_TICKS;   /* CCM may move it */
    HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_A].SETx2R = HRTIM_SET2R_PER | HRTIM_SET2R_TIMEVNT3;
    HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_A].RSTx2R = HRTIM_RST2R_CMP3 | HRTIM_RST2R_TIMEVNT4;

    /* Timer B (output side), enabled in buck only with the rectifier
     * (mode_switching_outputs): Q4 (TB2) gives Q3's bootstrap refresh from
     * the period start to CMP3; Q3 (TB1) carries the inductor current from
     * the pulse start (Timer D CMP3) to the rectifier's end (Timer D CMP4),
     * and is off by CMP2 = one dead time before the next refresh in any
     * case.  Off outside that window, so the DCM ring cannot push charge
     * back through it (2026-10-12, Q3 held on: 163 against 47 mA). */
    HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_B].CMP2xR = sw_period_ticks - DCM_REFRESH_DEADTIME_TICKS;
    HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_B].PERxR  = sw_period_ticks;   /* CCM stretches it */
    HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_B].CMP3xR = BOOTSTRAP_REFRESH_TICKS;
    HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_B].CMP4xR = DCM_PULSE_START_TICKS;   /* Q4 pulse start in boost/buck-boost */
    HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_B].SETx1R = HRTIM_SET1R_TIMEVNT5;
    HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_B].RSTx1R = HRTIM_RST1R_TIMEVNT6 | HRTIM_RST1R_CMP2;
    HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_B].SETx2R = HRTIM_SET2R_PER;
    HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_B].RSTx2R = HRTIM_RST2R_CMP3;
}

/**
 * hrtim_apply_boost_mode_static_leg — Configure Timer A for bootstrap-refreshed
 * static HIGH operation (boost mode input-side leg).
 *
 * In boost mode Timer A (input side) must hold CHA1 HIGH, with a brief LOW
 * pulse each period to recharge the bootstrap capacitor on the Q1 gate driver
 * (§5.4 bootstrap refresh design).
 *
 * Bootstrap refresh mechanism (CMP3-based, symmetric with buck mode):
 *   - At each Timer A period reset: CHA1 → LOW (RST source = TIMPER)
 *   - At count = BOOTSTRAP_REFRESH_TICKS (~200 ns): CHA1 → HIGH (SET source = CMP3)
 *   - CHA1 stays HIGH for the rest of the period (~4.8 µs at 200 kHz)
 *   CMP3xR is pre-programmed in hrtim_configure_compare_registers().
 *
 * Also restores Timer B (output side) to its switching configuration
 * (Set=EEV4|CMP2, Reset=TIMPER) after a potential buck-mode overwrite.
 *
 * During the 200 ns refresh pulse Timer B is simultaneously starting its
 * switching cycle (CHB1 also LOW at period reset).  Both low-side FETs Q2
 * (CHA2, after dead-time) and Q4 (CHB2, after dead-time) may be ON, clamping
 * inductor voltage to ~0 V.  Current change ΔI ≈ 0 over ~200 ns at 4.7 µH.
 * The boost blanking window (HRTIM_BLANKING_TICKS_BOOST = 2720 ticks = 500 ns)
 * covers the refresh pulse, preventing COMP1 false-trip on the switching
 * transient.  Verify safe operation during hardware bring-up.
 */
static void hrtim_apply_boost_mode_static_leg(void)
{
    /* Configure Timer A (input side) for CMP3-based bootstrap refresh.
     * CMP3xR is already set to BOOTSTRAP_REFRESH_TICKS in
     * hrtim_configure_compare_registers(); only SET/RST sources are changed. */
#if SYNC_RECT_ENABLED
    HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_A].RSTx1R = HRTIM_OUTPUTRESET_TIMPER;
    HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_A].SETx1R = HRTIM_OUTPUTSET_TIMCMP3;
#else
    /* Without dead-time insertion on Timer A the refresh is explicit: TA2
     * (Q2) is high from the period reset to CMP3 (set up once in
     * hrtim_configure_compare_registers); Q1 turns off at CMP2, one
     * DCM_REFRESH_DEADTIME_NS before the period reset, and back on at CMP4,
     * the same margin after Q2 turns off.                                  */
    HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_A].CMP2xR =
        sw_period_ticks - DCM_REFRESH_DEADTIME_TICKS;
    HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_A].RSTx1R = HRTIM_RST1R_CMP2;
    HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_A].SETx1R = HRTIM_OUTPUTSET_TIMCMP4;
#endif

    /* TA2 (Q2): the refresh only; no rectifier on the input leg in boost. */
    HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_A].CMP3xR = BOOTSTRAP_REFRESH_TICKS;
    HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_A].CMP4xR = DCM_PULSE_START_TICKS;
    HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_A].SETx2R = HRTIM_SET2R_PER;
    HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_A].RSTx2R = HRTIM_RST2R_CMP3;

    /* Timer B: Q4 (TB2) charges L1 from CMP4 to CMP2 (or the peak
     * comparator); Q3 (TB1) rectifies from Timer D CMP3 to CMP4 and is off
     * at the period start in any case, a pulse start (CMP4) before Q4. */
    HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_B].PERxR  = sw_period_ticks;
    HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_B].CMP4xR = DCM_PULSE_START_TICKS;
    HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_B].SETx2R = HRTIM_SET2R_CMP4;
    HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_B].RSTx2R = HRTIM_RST2R_CMP2 | HRTIM_RST2R_EXTVNT4;
    HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_B].SETx1R = HRTIM_SET1R_TIMEVNT5;
    HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_B].RSTx1R = HRTIM_RST1R_TIMEVNT6 | HRTIM_RST1R_PER;
#if !SYNC_RECT_ENABLED
    /* The PID ISR rewrites CMP2 every cycle (step 6b, up to
     * DCM_ON_TIME_CEIL_NS); until then the fixed DCM_MAX_ON_TIME_NS.      */
    HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_B].CMP2xR =
        DCM_PULSE_START_TICKS + MAX_ON_TIME_COUNTS;
#endif
}

/**
 * hrtim_apply_buck_boost_legs — REGULATOR_MODE_BUCK_BOOST (BUCK_BOOST_ENABLED):
 * Timer A as in buck (Q1 pulse CMP4 to CMP2, Q2 refresh from the period to
 * CMP3) and Timer B as in boost (Q4 pulse CMP4 to CMP2, Q3 not driven), so
 * Q1 and Q4 are on together and L1 charges from V_in.  When both turn off
 * the current freewheels from ground through Q2's body diode, through L1,
 * and into the output through Q3's.  The PID ISR writes the same CMP2 to
 * both timers.
 */
static void hrtim_apply_buck_boost_legs(void)
{
    hrtim_apply_buck_mode_static_leg();
    /* Q4 drops SW2 to ground at the same edge Q1 starts, and the IL_MON
     * amplifier rings on that step: Q1's comparator gets the boost blanking
     * here (hrtim_apply_buck_mode_static_leg restores the buck one).        */
    HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_A].CMP1xR =
        DCM_PULSE_START_TICKS + HRTIM_BLANKING_TICKS_BOOST;
#if !SYNC_RECT_ENABLED
    /* Q4 (TB2) pulses with Q1 (CMP4 to CMP2, or the peak comparator); Q3
     * (TB1) rectifies with Q2 (Timer D CMP3 to CMP4, off at the period
     * start in any case). */
    HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_B].SETx2R = HRTIM_SET2R_CMP4;
    HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_B].RSTx2R = HRTIM_RST2R_CMP2 | HRTIM_RST2R_EXTVNT4;
    HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_B].SETx1R = HRTIM_SET1R_TIMEVNT5;
    HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_B].RSTx1R = HRTIM_RST1R_TIMEVNT6 | HRTIM_RST1R_PER;
    HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_B].CMP2xR =
        DCM_PULSE_START_TICKS + MAX_ON_TIME_COUNTS;
#endif
}

/**
 * mode_switching_outputs — HRTIM outputs enabled in a mode.
 *   buck:        TA1 TA2 (pulse, Q2 refresh); phase 2 off, Q3 conducts in
 *                reverse.  2026-10-12, 20 V no load: holding Q3 on let the
 *                DCM ring push output charge back into V_in through Q1's
 *                body diode, and its bootstrap refresh rang SW2 by +-22 V;
 *                the loop needed 163 mA of command against 47 mA with phase
 *                2 off.  Synchronous rectification by predicted conduction
 *                time is the planned replacement.
 *   boost:       HRTIM_BOOST_SWITCHING_OUTPUTS, TA1 TA2 (Q1 static, refresh)
 *   buck-boost:  TA1 TA2 (pulse, refresh), TB2 (pulse)
 */
static uint32_t mode_switching_outputs(RegulatorMode mode)
{
    /* Q3 (TB1) is enabled in every mode: it is only ever set by a
     * rectifier window (Timer D), which is parked while
     * regulator_sr_enable is 0.  Buck adds phase 2 (Q3 window, Q4 refresh)
     * only with the rectifier on (the PID ISR follows changes in buck). */
    if (mode == REGULATOR_MODE_BUCK)
    {
        return HRTIM_BUCK_SWITCHING_OUTPUTS |
               (regulator_sr_enable ? (HRTIM_OUTPUT_TB1 | HRTIM_OUTPUT_TB2) : 0u);
    }
    if (mode == REGULATOR_MODE_BUCK_BOOST)
    {
        return HRTIM_BUCK_SWITCHING_OUTPUTS | HRTIM_OUTPUT_TB2 | HRTIM_OUTPUT_TB1;
    }
    return HRTIM_BOOST_SWITCHING_OUTPUTS | HRTIM_OUTPUT_TB1 | HRTIM_OUTPUT_TA1 | HRTIM_OUTPUT_TA2;
}

/**
 * change_mode_while_running — Reconfigure the HRTIM legs for new_mode (§5.3).
 * Called from the PID ISR (step 3b).  v_out_mv and voltage_mv go to the
 * mode log only: the setpoint ramp and the loop state carry over.
 */
static void change_mode_while_running(RegulatorMode new_mode, uint32_t v_out_mv,
                                      uint32_t voltage_mv)
{
    /* Mode change during RUNNING: reconfigure HRTIM for the new mode.
     * Disable all outputs during the transition to prevent a partial
     * switching state (§5.3, §11.4).                                  */
    hrtim_disable_all_outputs();

    {
        uint32_t k = regulator_mode_log_index % 8u;
        regulator_mode_log[k][0] = HAL_GetTick();
        regulator_mode_log[k][1] = (uint32_t)regulator_mode | ((uint32_t)new_mode << 8);
        regulator_mode_log[k][2] = voltage_mv;
        regulator_mode_log[k][3] = regulator_vin_filt_mv;
        regulator_mode_log[k][4] = v_out_mv;
        regulator_mode_log_index++;
    }
    regulator_mode = new_mode;
    if (regulator_ccm_active)
    {
        /* The DCM loop was held through CCM: resume it at the load. */
        pid_state.integrator     = (regulator_i_out_filt_ma > 0) ? (float)regulator_i_out_filt_ma : 0.0f;
        pid_state.previous_error = 0.0f;
    }
    ccm_leave(REGULATOR_CCM_EXIT_MODE);
    hrtim_set_switching_period(new_mode);

    /* Reconfigure the static and switching legs for the new mode */
    if (regulator_mode == REGULATOR_MODE_BUCK)
    {
        hrtim_apply_buck_mode_static_leg();
    }
    else if (regulator_mode == REGULATOR_MODE_BUCK_BOOST)
    {
        hrtim_apply_buck_boost_legs();
    }
    else
    {
        hrtim_apply_boost_mode_static_leg();
    }
    hrtim_park_sr();      /* the next PID cycle programs the new mode's window */
    hrtim_update_now();
    hrtim_restart_counters();
    buck_phase2_on = (regulator_mode == REGULATOR_MODE_BUCK) && regulator_sr_enable;
    HAL_HRTIM_WaveformOutputStart(&hhrtim1, mode_switching_outputs(regulator_mode));
    skip_state_reset_pulsing();

    /* Nothing else changes: the setpoint ramp lives above the switching
     * mode (step 4a) and the loop commands output current in every mode
     * (step 5), so the transfer is bumpless.  Until 2026-10-12 this
     * restarted soft-start from V_out and zeroed the integrator; in the
     * middle of an 80 V/s ramp that left the loop asking for almost nothing
     * (buck-boost at 23 V stalled and drooped, bench 2026-10-11/12).      */
}

/**
 * hrtim_disable_all_outputs — Disable all HRTIM outputs immediately.
 *
 * All FETs go to their idle/fault state (INACTIVE = LOW).
 * Used in regulator_stop() and enter_fault().
 */
static void hrtim_disable_all_outputs(void)
{
    HAL_HRTIM_WaveformOutputStop(&hhrtim1,
                                  HRTIM_OUTPUT_TA1 | HRTIM_OUTPUT_TA2 |
                                  HRTIM_OUTPUT_TB1 | HRTIM_OUTPUT_TB2);
}

/**
 * power_path_enable — Assert INPUT_EN and OUTPUT_EN GPIOs.
 */
static void power_path_enable(void)
{
    HAL_GPIO_WritePin(PIN_INPUT_EN_PORT,  PIN_INPUT_EN_PIN,  GPIO_PIN_SET);
    /* OUTPUT_EN stays low here: the PID ISR (step 4c) connects VBUS once
     * V_out is regulating, if OUTPUT_SWITCH_ENABLED (regulator_config.h). */
    switch_pulse_cancel();
    OUTPUT_EN_WRITE(GPIO_PIN_RESET);
    output_switch_on = false;
    OUTPUT_DIS_WRITE(GPIO_PIN_RESET);
}

/**
 * power_path_disable — Deassert INPUT_EN and OUTPUT_EN GPIOs.
 */
static void power_path_disable(void)
{
    switch_pulse_cancel();
    output_switch_on = false;
    HAL_GPIO_WritePin(PIN_INPUT_EN_PORT,  PIN_INPUT_EN_PIN,  GPIO_PIN_RESET);
    OUTPUT_EN_WRITE(GPIO_PIN_RESET);
    OUTPUT_DIS_WRITE(GPIO_PIN_SET);   /* discharge VBUS (never in the battery-load build) */
}

/**
 * determine_mode_from_voltages — Pick the switching mode (§5.1).
 *
 * Buck under regulator_bb_up_pm of V_in (back from buck-boost under
 * regulator_bb_down_pm; BB_UP_PERMILLE), boost above V_in + BB_ABOVE_VIN_MV
 * with BB_HYSTERESIS_MV, buck-boost between.  The setpoint says where the output is headed; leaving
 * buck-boost also needs V_out to be there, because buck and boost only have
 * authority on their own side of V_in (2026-10-11: boost entered with V_out
 * 2.6 V under V_in pinned the output at V_in less a diode drop, and its DCM
 * on-time bound shrinks toward zero as V_out approaches V_in).  So buck and
 * boost never meet directly: buck-boost works at any ratio and carries the
 * output across V_in, whichever way the setpoint or V_in moves.
 *
 * @param v_in_mv       Filtered input voltage (regulator_vin_filt_mv).
 * @param v_setpoint_mv Slewed setpoint (regulator_commanded_mv).
 * @param v_out_mv      V_out estimate.
 */
static RegulatorMode determine_mode_from_voltages(uint32_t v_in_mv,
                                                   uint32_t v_setpoint_mv,
                                                   uint32_t v_out_mv)
{
    const uint32_t up = v_in_mv * regulator_bb_up_pm;     /* mV x 1000, 32 bits to 4 kV */
    const uint32_t dn = v_in_mv * regulator_bb_down_pm;
    const uint32_t hi = v_in_mv + BB_ABOVE_VIN_MV;
    const uint32_t h  = BB_HYSTERESIS_MV;
    switch (regulator_mode)
    {
        case REGULATOR_MODE_BUCK:
            return (v_setpoint_mv * 1000u > up) ? REGULATOR_MODE_BUCK_BOOST : REGULATOR_MODE_BUCK;
        case REGULATOR_MODE_BOOST:
            /* Also on a sag: boost below the band cannot pull V_out back up
             * (its discharge voltage V_out - V_in + Vd goes to a diode drop,
             * the window caps the pulse; 2026-10-15, 28 V into 25 ohm sat at
             * 22 V in boost). */
            return (v_setpoint_mv + h < hi || v_out_mv + REGULATOR_BOOST_FALLBACK_MV < hi)
                       ? REGULATOR_MODE_BUCK_BOOST : REGULATOR_MODE_BOOST;
        default:
            if (v_setpoint_mv > hi + h && v_out_mv > hi) { return REGULATOR_MODE_BOOST; }
            /* and V_out within buck's reach (under the way up) */
            if (v_setpoint_mv * 1000u < dn && v_out_mv * 1000u < up) { return REGULATOR_MODE_BUCK; }
            return REGULATOR_MODE_BUCK_BOOST;
    }
}

/**
 * enter_fault — Transition to FAULT state from any context.
 *
 * Safe to call from ISR (no FreeRTOS API).
 *
 * @param source  Bitmask of fault source(s).
 */
static void enter_fault(RegulatorFaultSource source)
{
    dbg_trig_fire(DBG_TRIG_FAULT);   /* scope trigger (dbg_trig.h) */
    regulator_hx_frozen = 1u;   /* the hand-over ring keeps the cycles before the fault */
    /* Disarm the fault IRQ first: dropping INPUT_EN below makes VS_GOOD fall,
     * and a stuck fault line must not re-enter the ISR (see fault ISR).    */
    hrtim_fault_irq_disarm();

    /* Record fault source FIRST before disabling outputs */
    regulator_last_fault_source = source;
    regulator_fault_tick_ms     = HAL_GetTick();

    /* Leave RUNNING before the outputs go off, for the same reason as in
     * regulator_stop(): the Timer A period ISR re-enables TA1 every period
     * while RUNNING, and it can preempt this function between the disable
     * below and a state change at the end.                                  */
    regulator_state  = REGULATOR_STATE_FAULT;
    regulator_ccm_ilim_ramp_ma_s = 0u;

    /* Disable switching outputs (belt-and-suspenders: hardware fault logic
     * already forces them to INACTIVE, but also do it in software)          */
    hrtim_disable_all_outputs();
    uc_leave();   /* unified modulation's program out (preloaded, taken at the next start) */
    ccm_leave(REGULATOR_CCM_EXIT_STOP);
    bench_pwm_restore();

    /* Zero DAC — comparator threshold = 0 → additional safety (§4.4); the
     * sawtooth loads it at the next Timer E period start. */
    slope_comp_set_ramp(0u, 0u);

    /* Stop timers */
    TIM6->CR1 &= ~TIM_CR1_CEN;   /* stop TIM6 (slope comp) */
    TIM7->CR1 &= ~TIM_CR1_CEN;   /* stop TIM7 (PID)        */

    /* Drop the input and output paths.  INPUT_EN low is also the first half
     * of the ENABLE toggle the ADM1270 needs to re-arm after a current trip,
     * and starts its cool-down (see regulator_clear_fault).                */
    power_path_disable();

    /* Update shared state for PD stack */
    regulator_fault  = true;
    regulator_ready  = false;
}

static void record_fault_snapshot(uint32_t v_out_mv, uint32_t v_in_mv,
                                  uint32_t v_setpoint_mv)
{
    regulator_fault_snapshot[0] = v_out_mv;
    regulator_fault_snapshot[1] = v_in_mv;
    uint32_t scan = adc_monitor_latest_scan();
    regulator_fault_snapshot[2] = adc_monitor_vd_at(scan);
    regulator_fault_snapshot[3] = regulator_vout_est_raw;
    regulator_fault_snapshot[4] = v_setpoint_mv;
    regulator_fault_snapshot[5] = regulator_skip_events;
    for (uint32_t k = 0u; k < ADC1_DMA_SCANS; k++)   /* oldest first */
    {
        scan = (scan + 1u) % ADC1_DMA_SCANS;
        regulator_fault_trace[k] = adc_monitor_vd_at(scan);
    }
}

/**
 * software_safety_checks_pass — Check all software safety conditions (§10.2).
 *
 * v_setpoint_mv is the slewed setpoint (UVP, V_in range); ovp_ref_mv is what
 * the relative OVP is measured against (regulator_ovp_ref_mv, PID ISR step
 * 4a).  Returns true if all conditions are within bounds.  Returns false and
 * calls enter_fault() if any condition is violated.
 */
static bool software_safety_checks_pass(uint32_t v_out_mv,
                                         uint32_t v_in_mv,
                                         uint32_t v_setpoint_mv,
                                         uint32_t ovp_ref_mv,
                                         RegulatorMode mode)
{
    /* --- 1. Absolute OVP (§10.2) --- */
    if (v_out_mv > OVP_ABSOLUTE_MV)
    {
        record_fault_snapshot(v_out_mv, v_in_mv, v_setpoint_mv);
        enter_fault(REGULATOR_FAULT_SW_OVP);
        return false;
    }

    /* --- 2. Relative OVP --- */
    if (v_setpoint_mv > 0u)
    {
        uint32_t ovp_threshold = (ovp_ref_mv * OVP_RELATIVE_PCT) / 100u;
        /* Held OVP_RELATIVE_CYCLES PID cycles: VD_MON bursts that alternate
         * period to period (5 of 9 samples at 5.5-7.3 V among 5.0 V ones,
         * which the output caps cannot do) tripped it at the 5 V restart
         * after an EPR hard reset, twice on 2026-11-03.  The absolute OVP
         * above stays immediate. */
        static uint8_t ovp_cycles = 0u;
        if (v_out_mv > ovp_threshold) { if (ovp_cycles < 0xFFu) { ovp_cycles++; } }
        else                          { ovp_cycles = 0u; }
        if (ovp_cycles >= OVP_RELATIVE_CYCLES)
        {
            ovp_cycles = 0u;
            record_fault_snapshot(v_out_mv, v_in_mv, v_setpoint_mv);
            enter_fault(REGULATOR_FAULT_SW_OVP);
            return false;
        }

        /* --- 3. Relative UVP (only when not in soft-start) --- */
        if (!softstart_active && uvp_settle_ticks == 0u)
        {
            uint32_t uvp_threshold = (v_setpoint_mv * UVP_RELATIVE_PCT) / 100u;
            /* The current limit folds V_out on purpose (PPS Current Limit):
             * then the PD layer's floor, if lower. */
            const uint32_t cl_floor = regulator_cl_uvp_mv;
            if (regulator_ccm_limiting && cl_floor != 0u && cl_floor < uvp_threshold)
            {
                uvp_threshold = cl_floor;
            }
            if (v_out_mv < uvp_threshold)
            {
                record_fault_snapshot(v_out_mv, v_in_mv, v_setpoint_mv);
                enter_fault(REGULATOR_FAULT_SW_UVP);
                return false;
            }
        }
    }

#if BATTERY
    /* --- 3b. Power back into the input (battery load) --- */
    if (v_in_mv > regulator_battery_vin_start_mv + BATTERY_VIN_RISE_MV)
    {
        if (++battery_vin_rise_cycles >= BATTERY_VIN_RISE_CYCLES)
        {
            record_fault_snapshot(v_out_mv, v_in_mv, v_setpoint_mv);
            enter_fault(REGULATOR_FAULT_SW_VIN_RISE);
            return false;
        }
    }
    else
    {
        battery_vin_rise_cycles = 0u;
    }
#endif

    /* --- 4. V_in range check (§10.2) ---
     * Latched only when out of range for VIN_RANGE_PERSIST_CYCLES PID
     * cycles in a row.  Run 36 (2026-09-28, boost 28 V) faulted after 32 s
     * on one V_in sample of 27.8 V while every logged cycle read 23.0 to
     * 24.0 V and the scope's CH1 read 24.1 V; V_in has been the median of
     * three oversampled conversions since 2026-10-12 (step 1).  The supply
     * does not move in 1 ms; the ADM1270 and the FLT inputs cover the fast
     * cases.                                                             */
    bool vin_out_of_range;
    if (mode == REGULATOR_MODE_BUCK)
    {
        /* Buck requires V_in > V_out + margin. */
        vin_out_of_range = (v_in_mv < (v_setpoint_mv + BUCK_VIN_MARGIN_MV));
    }
    else if (mode == REGULATOR_MODE_BUCK_BOOST)
    {
        vin_out_of_range = false;   /* works at any V_out / V_in */
    }
    else
    {
        /* Boost requires V_in < V_out - margin */
        vin_out_of_range = (v_setpoint_mv > BOOST_VIN_MARGIN_MV) &&
                           (v_in_mv > (v_setpoint_mv - BOOST_VIN_MARGIN_MV));
    }
    if (!vin_out_of_range)
    {
        vin_range_cycles = 0u;
    }
    else if (++vin_range_cycles >= VIN_RANGE_PERSIST_CYCLES)
    {
        record_fault_snapshot(v_out_mv, v_in_mv, v_setpoint_mv);
        enter_fault(REGULATOR_FAULT_SW_VIN_RANGE);
        return false;
    }

    return true;
}
