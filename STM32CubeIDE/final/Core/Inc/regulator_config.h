/**
 * @file    regulator_config.h
 * @brief   Centralized hardware constants, pin mappings, and compile-time
 *          configurable parameters for the buck-boost regulator firmware.
 *
 * This file is the single point of truth for all hardware-derived constants
 * in the firmware (NLSpec §2.1).  Every pin mapping and every numeric constant
 * that comes from the schematic, the datasheet, or a deliberate design choice
 * lives here — NOT scattered across source files.
 *
 * Pin-mapping entry format (§2.1):
 *   - Pin name (schematic net label)
 *   - MCU port/pin identifier
 *   - Net label from schematic
 *   - Physical connection
 *   - Signal direction
 *
 * Constant entry format (§2.1):
 *   - Parameter name
 *   - Units
 *   - Valid range (where applicable)
 *   - Derivation reference
 *
 * Sources of truth (priority order, per spec §Meta):
 *   manual corrections > KiCad schematics > final.ioc > spec answers
 *
 * NLSpec conformance: v0.1.2j
 */

#ifndef REGULATOR_CONFIG_H
#define REGULATOR_CONFIG_H

#include "stm32g4xx_hal.h"

#ifdef __cplusplus
extern "C" {
#endif

/* =========================================================================
 * SECTION 1: ANALOG INPUT PIN MAPPINGS (Voltage and Current Sense)
 * =========================================================================*/

/**
 * VD_MON — Output voltage sense (V_out)
 * MCU pin : PA0 / ADC1_IN1
 * Net     : VD_MON (output.kicad_sch)
 * Physical: 100 kΩ / 5.82 kΩ resistive divider from V_out rail
 * Dir     : Analog input
 * NOTE    : IOC labels PA0 as VS_MON — this is an IOC labeling error.
 *           The schematic (higher priority) confirms PA0 = VD_MON (§2.2).
 */
#define PIN_VD_MON_PORT GPIOA
#define PIN_VD_MON_PIN GPIO_PIN_0
#define ADC_CHANNEL_VD_MON ADC_CHANNEL_1

/**
 * IL_MON — Inductor current sense
 * MCU pin : PA1 / ADC1_IN2 (shared with COMP1_INP)
 * Net     : IL_MON (dc-dc.kicad_sch)
 * Physical: U7 output; 5 mΩ shunt (R5).  Was INA281A2 (50 V/V); AD8410A
 *           on an adapter since 2026-11-22 (IL_MON_GAIN_VV, IL_MON_ZERO_MV);
 *           MCP6C02T-020 test part since 2026-12-08 (IL_SENSE_DIFF)
 * Dir     : Analog input (also COMP1 non-inverting input)
 */
#define PIN_IL_MON_PORT GPIOA
#define PIN_IL_MON_PIN GPIO_PIN_1
#define ADC_CHANNEL_IL_MON ADC_CHANNEL_2

/**
 * IL_MON_ADC / IL_REF — differential inductor-current sense (IL_SENSE_DIFF)
 * PB12 / ADC1_IN11 : IL_MON again (the amplifier output, wired to PA1 too)
 * PB1  / OPAMP3_VOUT = ADC1_INP12 = ADC1_INN11 : IL_REF, to the amp's REF pin
 * ADC1 channel 11 in differential mode converts PB12 - PB1: VINN[i] is the
 * pin of ADCx_INP[i+1] (RM0440 Table 163).  PA1's own pair (channel 2) would
 * need PA2 (LPUART1_TX), and OPAMP1/2's outputs (PA2, PA6) are taken.
 */
#define PIN_IL_ADC_PORT GPIOB
#define PIN_IL_ADC_PIN GPIO_PIN_12
#define PIN_IL_REF_PORT GPIOB
#define PIN_IL_REF_PIN GPIO_PIN_1
/** PB2 / OPAMP3_VINM0: OPAMP3's feedback, wired to the REF node after the
 *  isolation resistor (il_sense.c), with a small cap from PB1. */
#define PIN_IL_FB_PORT GPIOB
#define PIN_IL_FB_PIN GPIO_PIN_2

/**
 * VS_MON_A4 — Input voltage sense (V_in)
 * MCU pin : PA4 / ADC2_IN17
 * Net     : VS_MON (input.kicad_sch)
 * Physical: 100 kΩ / 5.82 kΩ resistive divider from V_in rail
 * Dir     : Analog input
 * NOTE    : V_in is on ADC2 because PA4 is not available on ADC1 for
 *           this package (§8.5).
 */
#define PIN_VS_MON_PORT GPIOA
#define PIN_VS_MON_PIN GPIO_PIN_4
#define ADC_CHANNEL_VS_MON ADC_CHANNEL_17

/**
 * ID_MON — Output current sense (I_out, delivery current)
 * MCU pin : PC1 / ADC1_IN7
 * Net     : ID_MON (output.kicad_sch)
 * Physical: INA281A2 (U8) output; 12 mΩ shunt (R6), 50 V/V gain
 * Dir     : Analog input
 * Resolved: Round 3 Q2, confirmed from final.ioc pin labels (§3.3).
 */
#define PIN_ID_MON_PORT GPIOC
#define PIN_ID_MON_PIN GPIO_PIN_1
#define ADC_CHANNEL_ID_MON ADC_CHANNEL_7

/**
 * IS_MON — Input current sense (I_in, source current)
 * MCU pin : PB0 / ADC1_IN15
 * Net     : IS_MON (input.kicad_sch)
 * Physical: INA293A2 (U6) output; 5 mΩ shunt (R25, confirmed physical
 *           inspection), 50 V/V gain
 * Dir     : Analog input
 * Resolved: Round 3 Q2 + Q3 — R25 = 5 mΩ (schematic shows 2 mΩ, stale).
 */
#define PIN_IS_MON_PORT GPIOB
#define PIN_IS_MON_PIN GPIO_PIN_0
#define ADC_CHANNEL_IS_MON ADC_CHANNEL_15

/* =========================================================================
 * SECTION 2: COMPARATOR OUTPUT PIN
 * =========================================================================*/

/**
 * COMP1_OUT — Comparator 1 output (routes to HRTIM EEV4)
 * MCU pin : PA6
 * Net     : COMP1_OUT (dc-dc.kicad_sch)
 * Physical: COMP1 output pin; connects HRTIM external event 4 (EEV4)
 * Dir     : Digital output (from COMP1 peripheral)
 */
#define PIN_COMP1_OUT_PORT GPIOA
#define PIN_COMP1_OUT_PIN GPIO_PIN_6

/* =========================================================================
 * SECTION 3: HRTIM OUTPUT PIN MAPPINGS (Gate Drive Signals)
 * =========================================================================*/

/**
 * PHASE_1_P (CHA1) — Timer A Output 1, input-side high-side FET drive
 * MCU pin : PA8 / HRTIM1_CHA1
 * Net     : PHASE_1_P (dc-dc.kicad_sch)
 * Physical: uP1966E (U1) high-side input; drives Q1 (EPC2306/EPC2302)
 * Dir     : Digital output (HRTIM-controlled)
 * Buck    : Switches (Set=Period, Reset=EEV4)
 * Boost   : Static HIGH (forced)
 */
#define PIN_CHA1_PORT GPIOA
#define PIN_CHA1_PIN GPIO_PIN_8

/**
 * PHASE_1_N (CHA2) — Timer A Output 2, input-side low-side FET drive
 * MCU pin : PA9 / HRTIM1_CHA2
 * Net     : PHASE_1_N (dc-dc.kicad_sch)
 * Physical: uP1966E (U1) low-side input; drives Q2 (EPC2306/EPC2302)
 * Dir     : Digital output (HRTIM-controlled, complementary to CHA1)
 */
#define PIN_CHA2_PORT GPIOA
#define PIN_CHA2_PIN GPIO_PIN_9

/**
 * PHASE_2_P (CHB1) — Timer B Output 1, output-side high-side FET drive
 * MCU pin : PA10 / HRTIM1_CHB1
 * Net     : PHASE_2_P (dc-dc.kicad_sch)
 * Physical: uP1966E (U3) high-side input; drives Q3 (EPC2306/EPC2302)
 * Dir     : Digital output (HRTIM-controlled)
 * Buck    : Static HIGH (forced)
 * Boost   : Switches (Set=EEV4, Reset=Period)
 */
#define PIN_CHB1_PORT GPIOA
#define PIN_CHB1_PIN GPIO_PIN_10

/**
 * PHASE_2_N (CHB2) — Timer B Output 2, output-side low-side FET drive
 * MCU pin : PA11 / HRTIM1_CHB2
 * Net     : PHASE_2_N (dc-dc.kicad_sch)
 * Physical: uP1966E (U3) low-side input; drives Q4 (EPC2306/EPC2302)
 * Dir     : Digital output (HRTIM-controlled, complementary to CHB1)
 */
#define PIN_CHB2_PORT GPIOA
#define PIN_CHB2_PIN GPIO_PIN_11

/* =========================================================================
 * SECTION 4: HRTIM FAULT INPUT PIN MAPPINGS
 * =========================================================================*/

/**
 * VS_GOOD — Input power-good (HRTIM FLT1)
 * MCU pin : PA12 / HRTIM1_FLT1  (power board J1.16)
 * Net     : VS_GOOD = ADM1270 (U5) PWRGD, open-drain, R31 100k to +3V3
 * Physical: High when the switched input rail VS is above the FB_PG
 *           threshold: VS > 4.60 V rising / < 4.46 V falling
 *           (R28 100k + R29 4.3k over R32 29k, 1.0 V ref, 30 mV hyst).
 *           LOW whenever INPUT_EN is low (VS off), on VIN over-voltage
 *           (> 57.7 V, OV divider R34/R35), or after an ADM1270 current trip.
 * Dir     : Digital input, active-low (fault asserts when input goes LOW)
 * Effect  : Any assertion forces ALL HRTIM outputs to safe state (all FETs off)
 * Note    : Only meaningful while the input path is enabled, so the FLT
 *           interrupts are armed only in RUNNING (see regulator.c).
 */
#define PIN_VS_GOOD_PORT GPIOA
#define PIN_VS_GOOD_PIN GPIO_PIN_12

/**
 * IS_GOOD — Input over-current latch (HRTIM FLT2)
 * MCU pin : PA15 / HRTIM1_FLT2  (power board J1.17)
 * Net     : IS_GOOD = ADM1270 (U5) ~FAULT, open-drain, R30 100k to +3V3
 * Physical: Pulled LOW when the ADM1270 shuts its FET off after an SOA
 *           over-current: > 9.8 A (49 mV across R25 5 mΩ, ISET=VCAP) for
 *           2 ms (C_TIMER 20 nF), or > 20 A instantly (severe OC, ~2 µs).
 *           Latch-off mode (~FAULT not tied to ENABLE): stays low until
 *           TIMER_OFF has recharged (ADM1270_COOLDOWN_MS) AND INPUT_EN is
 *           toggled low → high.
 * Dir     : Digital input, active-low (fault asserts when input goes LOW)
 */
#define PIN_IS_GOOD_PORT GPIOA
#define PIN_IS_GOOD_PIN GPIO_PIN_15

/* =========================================================================
 * SECTION 5: POWER PATH CONTROL GPIO
 * =========================================================================*/

/**
 * INPUT_EN — Enables input power path
 * MCU pin : PC7
 * Net     : INPUT_EN (input.kicad_sch)
 * Physical: ADM1270 gate control enable signal, active HIGH (confirmed)
 * Dir     : GPIO output
 * Usage   : Assert HIGH before enabling switching; deassert on fault/shutdown.
 */
#define PIN_INPUT_EN_PORT GPIOC
#define PIN_INPUT_EN_PIN GPIO_PIN_7

/**
 * ADM1270_COOLDOWN_MS — Minimum INPUT_EN low time after an ADM1270 current
 * trip before it can be re-enabled.  TIMER_OFF off-time
 * t = V_TMROFFH × C_TIMER_OFF / I_TMROFF = 2.0 V × 50 nF / 1 µA = 100 ms
 * typical; 2.04 V × 55 nF / 0.85 µA ≈ 132 ms worst case (datasheet Rev. A
 * p.4 limits, ±10 % cap).  Rounded up for margin.
 */
#define ADM1270_COOLDOWN_MS 150u

/**
 * INPUT_PGOOD_TIMEOUT_MS — Maximum wait for VS_GOOD after asserting INPUT_EN.
 * The ADM1270 soft-starts VS under its (folded-back) current limit; the
 * FET gate slews at 25 µA, so a few ms is typical.  A timeout means no/low
 * VIN, VIN over-voltage, or the ADM1270 tripped charging VS (short on VS).
 */
#define INPUT_PGOOD_TIMEOUT_MS 50u

/**
 * OUTPUT_EN — Enables output power path
 * MCU pin : PC8
 * Net     : OUTPUT_EN
 * Physical: Output path enable signal, active HIGH (confirmed)
 * Dir     : GPIO output
 * Usage   : Assert HIGH before switching; deassert on fault/shutdown.
 */
#define PIN_OUTPUT_EN_PORT GPIOC
#define PIN_OUTPUT_EN_PIN GPIO_PIN_8

/**
 * OUTPUT_DIS — Discharges output path
 * MCU pin : PC9
 * Net     : OUTPUT_DIS
 * Physical: Output path discharge signal, active HIGH (confirmed)
 * Dir     : GPIO output
 * Usage   : Assert (HIGH) during FAULT and IDLE states to bleed VBUS.
 */
#define PIN_OUTPUT_DIS_PORT GPIOC
#define PIN_OUTPUT_DIS_PIN GPIO_PIN_9

/* =========================================================================
 * SECTION 6: HRTIM TIMING CONSTANTS
 * =========================================================================*/

/**
 * SYSCLK_HZ — System clock frequency in Hz.
 * Units  : Hz
 * Value  : 170 MHz (STM32G474, confirmed final.ioc PLL configuration).
 * Purpose: Single source of truth for all time-to-tick conversions.
 */
#define SYSCLK_HZ  170000000UL

/**
 * HRTIM_PRESCALER_MUL — HRTIM internal clock multiplier (DLL factor).
 * Units  : dimensionless
 * Value  : 32 (CKPSC = 0 = MUL32 in STM32CubeMX, confirmed final.ioc).
 * Purpose: HRTIM counter resolution = 1 / (SYSCLK_HZ × HRTIM_PRESCALER_MUL)
 *          = 1 / (170 MHz × 32) = 183.82 ps/tick.
 */
#define HRTIM_PRESCALER_MUL  32UL

/**
 * HRTIM_SWITCHING_FREQ_HZ — Base switching frequency.
 * Units  : Hz
 * Value  : 200 kHz (5.0 µs period).  The master timer runs at it in every
 *          mode (the ADC1 trigger, ADC_VD_SAMPLE_END_NS), and so do Timers
 *          A-D in boost and buck-boost.  Buck may run at BUCK_FSW_KHZ_400
 *          (section 6b), an integer multiple, so the ADC trigger keeps its
 *          phase in the switching period.
 */
#define HRTIM_SWITCHING_FREQ_HZ  200000UL

/**
 * HRTIM_NS_TO_TICKS — Convert a nanosecond duration to HRTIM timer counts.
 * Formula : ticks = ns × SYSCLK_HZ × HRTIM_PRESCALER_MUL / 1 000 000 000
 *                 = ns × (SYSCLK_HZ / 1 000 000) × HRTIM_PRESCALER_MUL / 1 000
 * Note    : Uses uint64_t intermediary to prevent 32-bit overflow for inputs
 *           up to ~780 ns.  Evaluated entirely at compile time for constant ns.
 * Examples: 100 ns → 544 ticks, 200 ns → 1088 ticks, 500 ns → 2720 ticks.
 */
#define HRTIM_NS_TO_TICKS(ns) \
    ((uint32_t)((uint64_t)(ns) * (SYSCLK_HZ / 1000000UL) * HRTIM_PRESCALER_MUL / 1000UL))

/** The same for a runtime value in 32-bit arithmetic (a 64-bit divide in the
 *  PID ISR costs ~1 % of the CPU); exact for ns below 789 000.            */
#define HRTIM_NS_TO_TICKS_RT(ns) \
    (((uint32_t)(ns) * (uint32_t)((SYSCLK_HZ / 1000000UL) * HRTIM_PRESCALER_MUL)) / 1000u)

/**
 * HRTIM_PERIOD_COUNTS — HRTIM period register value; sets switching frequency.
 * Units  : HRTIM timer counts (183.82 ps/count at MUL32 prescaler)
 * Derive : SYSCLK_HZ × HRTIM_PRESCALER_MUL / HRTIM_SWITCHING_FREQ_HZ
 *          = 170e6 × 32 / 200e3 = 27 200 (exact). (§5.5)
 * Range  : [5440, 54400]   (100 kHz to 1 MHz)
 */
#define HRTIM_PERIOD_COUNTS \
    ((uint32_t)(HRTIM_PRESCALER_MUL * (SYSCLK_HZ / HRTIM_SWITCHING_FREQ_HZ)))

_Static_assert(HRTIM_PERIOD_COUNTS >= 5440u && HRTIM_PERIOD_COUNTS <= 54400u,
               "HRTIM_PERIOD_COUNTS out of valid range [5440, 54400]");

/**
 * PCMC_RAMP_STEP_TICKS — DAC3 CH1 sawtooth step interval (Timer E CMP2 in
 * dual-channel-DAC mode, plans/peak-current-mode.md).
 * 425 ticks = 78.1 ns: 64 steps per 200 kHz period, 32 per 400 kHz (both
 * periods divide exactly, so the last step coincides with the roll-over and
 * is dropped, RM0440 Table 255).  Above DAC3's update limit (HFSEL = 10 at
 * 170 MHz: 7 AHB cycles, 41 ns).
 */
#define PCMC_RAMP_STEP_TICKS 425u

/**
 * PCMC_DCM_DEFAULT — regulator_pcmc_dcm at boot: 1 = COMP1 ends DCM pulses
 * (regulator.c step 6a); 0 = the predicted on-time ends them, COMP1 at
 * PEAK_PROTECT only (as before 2026-11-22).
 * 0: on the bench (2026-11-22, bench/results/2026-11-22/pcmc) IL_MON (the
 * AD8410A adapter) does not follow L1's current during Q1's on-time: it
 * holds for ~1 us (DCM) to ~1.9 us (CCM) after turn-on and catches up near
 * turn-off, so COMP1 never trips before the CMP2 backstop.  It does follow
 * the discharge (SW1 low, SW2 steady).
 */
#ifndef PCMC_DCM_DEFAULT
#define PCMC_DCM_DEFAULT 0u
#endif

/**
 * PCMC_DELAY_NS — IL crossing the threshold to the inductor current
 * stopping its rise: AD8410A, COMP1, HRTIM, gate driver, FET.  Assumed
 * 200 ns (Dan to confirm on the bench); the threshold is set this much
 * current below the peak (regulator_pcmc_delay_ns at runtime).
 */
#ifndef PCMC_DELAY_NS
#define PCMC_DELAY_NS 200u
#endif
/**
 * Buck CCM peak current mode (regulator.c step 6c, buck_ccm.h pcmc_ccm_*).
 * PCMC_CCM_DEFAULT     regulator_pcmc_ccm at boot: 1 = in buck CCM, after the
 *                      entry's open-loop window, the voltage loop's average-
 *                      current command sets COMP1's sawtooth and COMP1 ends Q1
 *                      in every second period; 0 = the duty law (as before);
 *                      2 = peak current mode is the buck's only mode: forced
 *                      CCM from the first PID cycle of a start (soft-start
 *                      and the output switch open included), no open-loop
 *                      window, and none of the load / band / ramp-down / switch
 *                      exits to DCM.  Light load is the valley going negative
 *                      (the command may go to -PCMC_CCM_I_MIN_MA), not DCM.
 *                      The safety exits stay (BAD_CONFIG, VIN_RISE, DUTY, a
 *                      mode change out of buck), and re-enter at once.
 *                      Q4's refresh every regulator_ccm_refresh_interval_ns
 *                      (N periods, N >= 2, Timer B's period <= 65535 ticks).
 *                      Forces Q4's refresh to every second period at least
 *                      (the AD8410A holds IL_MON ~1-1.7 us after an SW2 step,
 *                      bench 2026-11-22 "IL_MON blind spot").
 * PCMC_CCM_MARGIN_NS   CMP2 backstop = tracked on-time + the larger of this
 *                      and 1/8 of it.  Q2 turns on a dead time after the
 *                      backstop (Timer C), so a pulse COMP1 ends early
 *                      freewheels through Q2's reverse conduction until then.
 * PCMC_CCM_DELAY_NS    the threshold's lead for the delay from the true
 *                      current to Q1's turn-off (regulator_pcmc_ccm_delay_ns;
 *                      DCM's regulator_pcmc_delay_ns is separate).  0: at 6 V
 *                      the comparator ended Q1 with IL_MON at the DAC level
 *                      and 200 ns took 0.78 A off the average, which
 *                      collapsed V_out at the takeover (bench 2026-11-22).
 * PCMC_CCM_I_MAX_MA    ceiling on the voltage loop's command in this mode
 *                      (the peak itself is clamped at PEAK_PROTECT_MAX_MA, or
 *                      regulator_ccm_peak_ma when set).
 */
/* 0 (the duty law) in every build.  Mode 3 (PCMC_CCM_DE) was the USB-PD
 * default on 2026-11-30, but on the present IL_MON wiring (AD8410A adapter,
 * until the board rev) COMP1 ends pulses early on noise: on the scope V_out
 * dipped 400-600 mV every few ms wherever mode 3 ran (8.5-12 V, 0.44-0.81 V
 * p-p against 0.11-0.28 V in mode 0, down to -7.6 % at 9 V), and V_out
 * collapsed to SW_UVP at its entry on rising steps.  Mode 0 held 0.09-0.30 V
 * p-p (scope, HRES, 20 MHz) over PPS 5-21 V both ways and the fixed PDOs
 * (bench 2026-11-30 README, stress/midscope*, fullscope*).  Mode 3 stays
 * selectable at runtime (regulator_pcmc_ccm = 3) for testing. */
#ifndef PCMC_CCM_DEFAULT
#define PCMC_CCM_DEFAULT 0u
#endif
#define PCMC_CCM_MARGIN_NS 150u
#define PCMC_CCM_DELAY_NS  0u
#define PCMC_CCM_I_MAX_MA  8000u
/** PCMC_CCM_I_MIN_MA — the command's floor in mode 2, below 0: a falling
 *  setpoint with no load pulls the output down through Q2 (the duty law's
 *  forced CCM does the same).  The command, not the current: the average ran
 *  0.3 A (no slope floor) to 0.67 A (PCMC_CCM_SLOPE_PM 800) above it at 12 V
 *  (bench 2026-11-22), so with 500 mA a no-load output could not be held. */
#define PCMC_CCM_I_MIN_MA  1500u
#define PCMC_CCM_ONLY      2u
/** PCMC_CCM_SWITCH_FIRST — mode 2 runs DCM at light load and peak current mode
 *  above it, across auto CCM's Schmitt band (CCM_ENTER_PCT / CCM_EXIT_PCT of the
 *  DCM ceiling, CCM_MIN_DWELL, CCM_REENTRY_HOLD), and only with the output
 *  switch closed CCM_SWITCH_SETTLE cycles (regulator_pcmc_ccm_switch_first;
 *  0 = peak mode from the first PID cycle, as built 2026-11-22).  With the
 *  switch open, or at light load, the on-time is under ~0.5 us and COMP1 has no
 *  authority: V_out ran ahead of the soft-start into SW_OVP on every USB-PD
 *  attach, and an entry at 0.2 A (valley -1.9 A) ran 4.9 -> 5.9 V in 0.3 ms
 *  (bench 2026-11-30). */
/** PCMC_ENTRY_OFFSET_MA_PER_V — mode 2's entry from DCM seeds the voltage loop's
 *  integrator at the measured current less this many mA per volt of V_out
 *  (regulator_pcmc_entry_offset_ma_per_v).  Mode 2 settles with its command
 *  under I_out: -0.15..-0.2 A at 5 V, -0.3..-0.67 A at 12 V, -0.6..-0.7 A at
 *  20 V (bench 2026-11-22).  Seeded at I_out, 5 V went to 5.86 V in 0.3 ms
 *  into SW_OVP (bench 2026-11-30). */
#ifndef PCMC_ENTRY_OFFSET_MA_PER_V
#define PCMC_ENTRY_OFFSET_MA_PER_V 35u
#endif
#ifndef PCMC_CCM_SWITCH_FIRST
#define PCMC_CCM_SWITCH_FIRST 1u
#endif
/**
 * PCMC_CCM_DE — regulator_pcmc_ccm 3: peak current mode across DCM and CCM in
 * buck (bench 2026-11-30: DCM's on-time is blind to IL_MON because SW2, the
 * AD8410A's common mode, steps at Q1's turn-on).  Mode 2's CCM legs, so Q3 is
 * held on and SW2 sits at V_out except for Q4's refresh every N periods (in
 * the DCM tail when it fits, PCMC_DE_HOLDOFF_NS below), plus:
 * - Q2 emulates a diode: off at SR_END_FRACTION_PCT of the predicted discharge
 *   (i_thr L / V_out) less SR_END_MARGIN_NS; past the period's end the CCM edges
 *   stand.  In a DCM period Q2's period-start refresh is BOOTSTRAP_REFRESH_NS,
 *   as in the duty law's DCM.
 * - A peak floor: COMP1's threshold at least (V_in - V_out) / L x
 *   regulator_pcmc_de_min_on_ns (IL_MON overshoots under ~0.5 us, 2026-11-22).
 * - In when the measured current (regulator_ccm_i_avg_ma) reaches
 *   regulator_pcmc_de_enter_pct of the floor's full-rate load I_fl (and mode 2's
 *   switch conditions); the duty law's DCM runs before that.
 * - Below I_fl, with regulator_pcmc_de_skip_enable (PCMC_DE_SKIP_MV below), mode 3
 *   stays and skips pulses on the floor.  Without it the duty law's DCM (with its
 *   pulse skipping) takes over: out when the current falls under
 *   regulator_pcmc_de_exit_pct of I_fl after CCM_MIN_DWELL, or once the command
 *   has sat on the floor PCMC_DE_FLOOR_EXIT_CYCLES, or at once on the floor over
 *   the band.
 */
#define PCMC_CCM_DE 3u
#ifndef PCMC_DE_MIN_ON_NS
#define PCMC_DE_MIN_ON_NS 500u
#endif
#ifndef PCMC_DE_ENTER_PCT
#define PCMC_DE_ENTER_PCT 150u
#endif
#ifndef PCMC_DE_EXIT_PCT
#define PCMC_DE_EXIT_PCT 110u
#endif
#define PCMC_DE_FLOOR_EXIT_CYCLES 20u
/** Mode 3, Q4's refresh in the DCM tail (regulator_pcmc_de_tail_enable): the
 *  AD8410A holds IL_MON ~1-1.7 us after an SW2 step (bench 2026-11-22), so
 *  the refresh ends PCMC_DE_HOLDOFF_NS before the next Q1 turn-on and starts
 *  PCMC_DE_TAIL_GUARD_NS after L1's current is back at 0; it moves there with
 *  PCMC_DE_TAIL_HYST_NS of room.  At 200 kHz it fits on the floor at 5 V and
 *  up to ~1 us on-time at 9 V; at 400 kHz never. */
#ifndef PCMC_DE_TAIL_ENABLE_DEFAULT
#define PCMC_DE_TAIL_ENABLE_DEFAULT 1u
#endif
#define PCMC_DE_HOLDOFF_NS     1700u
#define PCMC_DE_TAIL_GUARD_NS   150u
#define PCMC_DE_TAIL_HYST_NS    100u
/** Mode 3 under the floor (regulator_pcmc_de_skip_enable): pulse skipping at
 *  the PID rate instead of the LIGHT_LOAD exit to the duty law.  Skip over
 *  v_cmd + PCMC_DE_SKIP_MV, resume under a third of it. */
/** PCMC_DE_OV_SKIP_ENABLE_DEFAULT — mode 3 skips its DCM pulses while V_out is over v_cmd + the skip band
 *  (regulator_pcmc_de_ov_skip_enable), whatever the command; 2026-12-07 load-drop SW_OVP. */
#ifndef PCMC_DE_OV_SKIP_ENABLE_DEFAULT
#define PCMC_DE_OV_SKIP_ENABLE_DEFAULT 1u
#endif
/** PCMC_DE_OV_SKIP_PERMILLE / _MIN_MV — that skip's band over v_cmd (regulator_pcmc_de_ov_skip_permille): per mille
 *  of the setpoint, at least the minimum.  Under OVP_RELATIVE_PCT; over mode 3's steady excursions (+218 mV at 21 V). */
#define PCMC_DE_OV_SKIP_PERMILLE 40u
#define PCMC_DE_OV_SKIP_MIN_MV   400u

#ifndef PCMC_DE_SKIP_ENABLE_DEFAULT
#define PCMC_DE_SKIP_ENABLE_DEFAULT 1u
#endif
#define PCMC_DE_SKIP_MV 60u
/** Mode 3 (peak_mode_de_cycle): the whole frame and the command's slow half are worked out again when V_in or
 *  V_out moved more than PCMC_DE_V_DB_MV (V_out's ripple at the ADC is ~70 mV: 50 mV redid it every other
 *  cycle, bench 2026-12-05), or PCMC_DE_REFRESH_CYCLES PID cycles went by (the bench tunables). */
#define PCMC_DE_V_DB_MV        250u
#define PCMC_DE_REFRESH_CYCLES 16u
/* Mode 3's backstop bound (pcmc_de_cap_ticks): L1 from 0 A to PCMC_DE_CAP_PCT of COMP1's threshold plus
 * PCMC_DE_CAP_ALLOW_MA at the measured slope.  COMP1 trips 0.1-0.5 A over its threshold, more at high V_out (bench
 * 2026-11-30; 2.63 A for 2.12 A at 21 V on 2026-12-06): threshold + 400 mA alone ended 23 % of the pulses at 21 V. */
#define PCMC_DE_CAP_PCT        125u
#define PCMC_DE_CAP_ALLOW_MA   400u
/* Mode 3's CCM shape (Q2 synchronous) needs the average current over half the ripple, +/- this percent
 * (pcmc_de_edges).  Volt-seconds alone kept a forced-CCM state at 0.83 A / 21 V (half ripple 1.55 A), and the shape
 * flipped CCM <-> DCM at the boundary until HW_FLT1 (bench 2026-12-06). */
#define PCMC_DE_CCM_HYST_PCT   15u
/** PCMC_CCM_LEB_MAX_NS — up to this tracked on-time, EEV4 keeps Q1's leading-edge
 *  blanking (TA CMP1) instead of the refresh-pulse mask (TB CMP1).  Bench test value. */
#define PCMC_CCM_LEB_MAX_NS 0u
/** PCMC_CCM_SLOPE_PM — buck CCM peak mode's slope compensation, at least this
 *  many permille of m2 = V_out / L (regulator_pcmc_ccm_slope_pm).  Bench
 *  2026-11-22, 12 V from 24.5 V at 400 kHz, refresh every 2nd period: with
 *  the formula alone (0.1 m2 at D 0.49) the comparator pulses rang in a
 *  short / long / medium pattern and V_out dipped 0.8-1.5 V about every
 *  4.5 ms (11 dips in 100 ms); 300: 9, 500: 2, 800 and 1000: none, the
 *  pulses' spread +-230 / 144 / 82 / 69 / 8 ns.  The average moves above the
 *  command with it (PCMC_CCM_I_MIN_MA). */
#define PCMC_CCM_SLOPE_PM 800u
/** PCMC_LOOP_CROSSOVER_HZ — LOOP_CROSSOVER_HZ in mode 2 while CCM runs with the
 *  output switch open (regulator_pcmc_loop_fc_hz): IL_MON's error at short
 *  on-times is an offset of a few hundred mA that the integrator has to
 *  remove within the 5 ms soft-start; at 100 Hz V_out fell 2.7 V behind and
 *  SW_UVP tripped at its end (bench 2026-11-22).  With the switch closed the
 *  loop counts C_ext's 250 uF, and 300 Hz there limit-cycled into the
 *  25.3 ohm resistor (V_out -1.1/+1.2 V at 400 kHz), so LOOP_CROSSOVER_HZ. */
#define PCMC_LOOP_CROSSOVER_HZ 300.0f

_Static_assert((HRTIM_PERIOD_COUNTS % PCMC_RAMP_STEP_TICKS) == 0u,
               "sawtooth steps must divide the period");

/**
 * HRTIM_BLANKING_NS_BUCK / HRTIM_BLANKING_NS_BOOST / BOOTSTRAP_REFRESH_NS
 * Source time-domain constants for blanking window and bootstrap pulse.
 * Adjust empirically using an oscilloscope on IL_MON and the switching nodes.
 */
/* 100 ns until run 4 (2026-09-27, 24 V in, no load).  At about 4.7 V out the
 * modulator fell into minimum pulses (258 ns, i.e. blanking plus the trip
 * delay) while the commanded threshold was 190 mV: the comparator tripped
 * at the end of blanking, forced CCM drove the inductor current negative,
 * and the output collapsed to -1.7 V in 40 us.  SW2 rings +-3 V for a few
 * hundred ns at each SW1 edge, so the INA281 output is not trusted before
 * that ring settles.  Run 5 with 300 ns was worse (the longer minimum pulse
 * put more energy into each cycle the modulator could not end early), and
 * the 100 us bounce it showed is the L1 / C_out resonance at no load, not
 * a comparator glitch, so 100 ns is restored.                              */
#define HRTIM_BLANKING_NS_BUCK   100u  /**< Buck blanking:  100 ns after switching edge */
#define HRTIM_BLANKING_NS_BOOST  500u  /**< Boost blanking: 500 ns covers bootstrap + ring */
#define BOOTSTRAP_REFRESH_NS     200u  /**< Bootstrap LOW pulse: 200 ns per gate driver spec */

/**
 * PHASE2_DEADTIME_NS — Timer B dead time between TB1 (Q3) and TB2 (Q4), both
 * edges (2026-10-12; CubeMX set 16 ticks, about 12 ns, tight against
 * gate-driver skew).  It matters where both are driven: bench PWM, and the
 * planned synchronous rectification.  The generator counts
 * tDTG = 1 / (8 x 170 MHz) = 0.735 ns, up to 511.
 */
#define PHASE2_DEADTIME_NS    50u
#define PHASE2_DEADTIME_TICKS ((PHASE2_DEADTIME_NS * 1360u + 500u) / 1000u)
_Static_assert(PHASE2_DEADTIME_TICKS <= 511u, "PHASE2_DEADTIME_NS over the 9-bit dead-time field");

/**
 * HRTIM_BLANKING_TICKS_BUCK — Comparator blanking window (CMP1) in buck mode.
 * Units  : HRTIM ticks; derived from HRTIM_BLANKING_NS_BUCK via HRTIM_NS_TO_TICKS.
 * Purpose: EEV4 (IL_MON comparator) is masked from period reset until CMP1 fires
 *          (HRTIM_TIMEEVFLT_BLANKINGCMP1).  Prevents false trips on switching
 *          ringing during the dead-time and turn-on transient. (§5.5, §7.3)
 * Compare: CMP1xR on Timer A (active leg in buck mode).
 */
#define HRTIM_BLANKING_TICKS_BUCK   HRTIM_NS_TO_TICKS(HRTIM_BLANKING_NS_BUCK)

/**
 * HRTIM_BLANKING_TICKS_BOOST — Comparator blanking window (CMP1) in boost mode.
 * Units  : HRTIM ticks; derived from HRTIM_BLANKING_NS_BOOST via HRTIM_NS_TO_TICKS.
 * Purpose: Must cover the bootstrap refresh pulse (BOOTSTRAP_REFRESH_TICKS) plus
 *          switching transient ringing.  Larger than buck because the boost static
 *          leg (CHA1) refresh pulse occupies the start of the period. (§5.5, §12.2)
 * Compare: CMP1xR on Timer B (active leg in boost mode).
 */
#define HRTIM_BLANKING_TICKS_BOOST  HRTIM_NS_TO_TICKS(HRTIM_BLANKING_NS_BOOST)

_Static_assert(HRTIM_BLANKING_TICKS_BUCK >= 544u &&
                   HRTIM_BLANKING_TICKS_BUCK <= 2720u,
               "HRTIM_BLANKING_TICKS_BUCK out of valid range [544, 2720]");
_Static_assert(HRTIM_BLANKING_TICKS_BOOST >= 1088u &&
                   HRTIM_BLANKING_TICKS_BOOST <= 5440u,
               "HRTIM_BLANKING_TICKS_BOOST out of valid range [1088, 5440]");

/**
 * BOOTSTRAP_REFRESH_TICKS — Duration of the bootstrap refresh LOW pulse (CMP3).
 * Units  : HRTIM ticks; derived from BOOTSTRAP_REFRESH_NS via HRTIM_NS_TO_TICKS.
 * Purpose: CMP3xR on the static leg timer is programmed to this value.  At each
 *          period reset the static leg output goes LOW (bootstrap cap charges
 *          through the gate driver bootstrap diode).  CMP3 fires after this
 *          interval and drives the output back HIGH. (§5.4)
 * Compare: CMP3xR on Timer B (buck static) or Timer A (boost static).
 * Constraint: Must be ≤ HRTIM_BLANKING_TICKS_BOOST so the refresh pulse on
 *             the boost static leg (CHA1) completes before COMP1 is unmasked.
 *             Also must be < HRTIM_PERIOD_COUNTS − MAX_ON_TIME_COUNTS to avoid
 *             overlap with the active switching phase.
 * NOTE: During the boost-mode refresh, both input (Q2) and output (Q4)
 *       low-side FETs are simultaneously ON for ~200 ns.  Inductor voltage is
 *       clamped to ~0 V; current change is negligible (ΔI ≈ 0 over 200 ns at
 *       4.7 µH).  Verify safe operation during hardware bring-up.
 */
#define BOOTSTRAP_REFRESH_TICKS  HRTIM_NS_TO_TICKS(BOOTSTRAP_REFRESH_NS)

_Static_assert(BOOTSTRAP_REFRESH_TICKS <= HRTIM_BLANKING_TICKS_BOOST,
               "BOOTSTRAP_REFRESH_TICKS must fit within boost blanking window");

/**
 * SYNC_RECT_ENABLED — Drive the low-side switch of the active leg (Q2 in
 * buck) as the synchronous rectifier.  Added 2026-09-27 after runs 1 to 5.
 *
 * With 1 the leg runs in forced continuous conduction: whenever the high
 * side is off the low side is on, so at no load the inductor current goes
 * negative every cycle (V_out / L for the rest of the period: about 5 A at
 * 5 V out), the output collapses within one PID period, and because the
 * INA281 current sense is unidirectional the comparator never sees the
 * negative current and the next charge phase runs to the backstop (runs 1,
 * 4 and 5: SW_OVP from 10 to 13 V overshoots).
 *
 * With 0 the inductor current freewheels through the low-side GaN FET's
 * reverse conduction and stops at zero (discontinuous conduction), and
 * regulator.c skips the charge pulses while V_out is above the setpoint.
 * The low side is still switched, but only for the bootstrap refresh: Q2 is
 * on for BOOTSTRAP_REFRESH_NS at the start of every period and the charge
 * pulse starts DCM_REFRESH_DEADTIME_NS after it ends.  Runs 6 to 18
 * (2026-09-27) left Q2 off entirely; the high-side bootstrap then only
 * charged while SW1 sat below the 5 V rail, Q1's gate drive starved, the
 * "pulses" on TP3 were 20 ns needles ringing at 25 MHz, and Q1 conducted
 * as a resistor of a few hundred ohms (about 60 mA into the 33 ohm bench
 * load whatever the DAC asked for, and it charged the idle output to 8 V
 * from Vin with every output disabled).  The cost of 0 is the
 * reverse-conduction drop (about 2 V for an EPC2302, dissipative at load).
 * Set to 1 once the converter regulates under a load that keeps the
 * inductor current positive, or once diode emulation exists.
 */
#define SYNC_RECT_ENABLED 0u

/**
 * Predictive synchronous rectification (2026-10-15, plans/ccm-predictive.md
 * phase 2), with SYNC_RECT_ENABLED 0.  The rectifier conducts from the end of
 * the charge pulse until shortly before the inductor current is predicted to
 * reach zero, and the body diode carries the rest: a DCM converter without
 * the 2 V diode drop in the freewheel path.
 *   buck        Q2 (TA2) rectifies; Q3 (TB1) is on from the pulse start to
 *               the same predicted end, Q4 (TB2) gives its bootstrap refresh
 *   boost       Q3 (TB1) rectifies
 *   buck-boost  Q2 and Q3 rectify together
 * The prediction is volt-second balance: t_dis = t_on * V_charge /
 * V_discharge, with the rectifier's discharge voltages (buck V_out, boost
 * V_out - V_in, buck-boost V_out), so it does not depend on L1's value.
 * The edges come from Timer C (Q2: CMP2 on, CMP3 off, Timer A events 3/4)
 * and Timer D (Q3: CMP3 on, CMP4 off, Timer B events 5/6); all four timers
 * are preloaded and updated together at the period (regulator.c).
 * SR_DEADTIME_NS        pulse switch off -> rectifier on
 * SR_END_FRACTION_PCT   rectifier off at this share of the predicted t_dis
 * SR_END_MARGIN_NS      ... less this
 * SR_MIN_WINDOW_NS      shorter windows are not switched (body diode only)
 * SR_ENABLE_DEFAULT     regulator_sr_enable at boot (runtime switch)
 * HRTIM_CMP_PARKED      a compare value the counter never reaches
 */
#define SR_DEADTIME_NS       50u
#define SR_END_FRACTION_PCT  85u
#define SR_END_MARGIN_NS     40u
#define SR_MIN_WINDOW_NS     60u
#define SR_ENABLE_DEFAULT    0u
#define HRTIM_CMP_PARKED     0xFFDFu

/**
 * OUTPUT_SWITCH_ENABLED — Whether regulator_start() asserts OUTPUT_EN.
 * Units  : boolean (0u or 1u)
 * Value  : 1u (bench, 2026-09-28 evening: boost at 28 V into a 330 ohm
 *          load, 85 mA / 2.4 W; Dan)
 * Purpose: With 1u the power path drives OUTPUT_EN high with INPUT_EN, so
 *          the Q5/Q6 output switch (through the R27/Q9 buffer Dan added
 *          2026-09-28) connects VBUS, and with it the 2 W 33 ohm bench load.
 *          With 0u OUTPUT_EN stays low for the whole run: the regulator runs
 *          into VOUTa alone (the scope is before the output FETs, Dan
 *          2026-09-27) and the load is out of circuit.  Set to 0u for the
 *          boost runs, where 28 V into 33 ohm would be 24 W.  OUTPUT_DIS is
 *          driven the same in either case.
 * Adjust : 1u for buck runs that want the bench load; back to 1u for real
 *          operation once the output switch is characterised.
 */
#define OUTPUT_SWITCH_ENABLED 1u

/**
 * OUTPUT_EN_SHARED_WITH_TCPP — PC8 also drives the TCPP0203 ENABLE pin.
 * Units  : boolean (0u or 1u)
 * Value  : 0u in PD_VBUS_PATH_CHARGER builds, 1u otherwise
 * Purpose: PD_VBUS_PATH_CHARGER (CMake option, default ON): the regulator's
 *          output switch is the Type-C VBUS gate and pd_vbus.c reads PC8 back
 *          as "VBUS on", so the regulator must keep driving it; the SRC1M1
 *          BSP is out of the link and does not touch PC8.
 *          OFF build (X-NUCLEO-SRC1M1 BSP linked, 2026-09-29 bench): the BSP
 *          holds PC8 high so the TCPP stays enabled for attach detection,
 *          and the regulator never writes OUTPUT_EN.  The power board's
 *          output switch then stays on while the board is powered, so its
 *          output must feed a switched path (the SRC1M1 VIN), never a bare
 *          load.
 */
#if (defined(PD_VBUS_PATH_CHARGER) && (PD_VBUS_PATH_CHARGER)) || (defined(BATTERY_LOAD) && (BATTERY_LOAD))
#define OUTPUT_EN_SHARED_WITH_TCPP 0u   /* battery load: the regulator owns the switch */
#else
#define OUTPUT_EN_SHARED_WITH_TCPP 1u
#endif

/**
 * OUTPUT_CONNECT_MARGIN_MV — How close V_out must be to the target before
 *          the PID ISR asserts OUTPUT_EN (step 4c in regulator.c).
 * Units  : mV
 * Value  : 1000u (2026-09-28)
 * Purpose: With OUTPUT_EN asserted at start, boost 28 V into 330 ohm
 *          faulted SW_UVP after 5 ms: the buck precharge sat at the 600 ns
 *          DCM_MAX_ON_TIME_NS cap and V_out stalled at 13.6 V, because
 *          charge per pulse falls as V_out nears V_in and the load took it
 *          all.  Connecting the load only once the final mode is regulating
 *          keeps the start at no load (runs 30 to 38) and makes the load a
 *          step the loop has to hold.
 */
#define OUTPUT_CONNECT_MARGIN_MV 1000u

/**
 * DCM_MAX_PEAK_MA — Peak inductor current the on-time law may command
 *          (SYNC_RECT_ENABLED 0).  The PID output is clamped to it too, so the
 *          integrator cannot wind past it.
 * Units  : mA
 * Value  : 6000u (2026-10-15; 2500u from 2026-09-28)
 * Purpose: DCM_MAX_ON_TIME_NS alone capped the pulse at 600 ns whatever the
 *          operating point.  That is 2.4 A at 5 V out from 24 V, but only
 *          1.2 A at 13.6 V, where charge per pulse was down to the 330 ohm
 *          load's need and buck stalled (boost start into the load, SW_UVP).
 *          Near V_in a fixed peak current delivers more charge per pulse, so
 *          the peak is the limit that keeps authority up there; 2.5 A keeps
 *          the low-V_out behaviour of runs 21 to 29.
 */
/* 2026-10-15: 6000 (from 2500) for the 25 ohm on VBUS: 15 V (9 W) needs
 * more than the ~7.7 W 2.5 A pulses carry; buck pulses are mostly
 * window-limited below this at 15 to 20 V. */
#define DCM_MAX_PEAK_MA 6000u

/**
 * DCM_MAX_PEAK_MA_BB — The same limit in buck-boost.  A buck-boost pulse
 *          delivers only L * I_pk^2 / 2 (2.9 W at 2.5 A and 200 kHz, before
 *          two diode drops): at 2.5 A the output held 18.3 V against a 24 to
 *          26 V target with the PID railed (2026-09-28 evening, 330 ohm).
 *          4 A is 7.5 W ideal, well under L1's 21 A saturation.
 * Units  : mA
 */
/* 2026-10-15: 10000 (from 4000): 24 V into 25 ohm is 0.96 A.  At 8000 the
 * loop railed at 22.7 V (about 1.0 A real: the model's ~150 mA offset and
 * two 2 V body diodes); the 5 -> 28 V ramp crosses this band at up to
 * 1.08 A.  10 A: 1.96 us charge + 1.85 us discharge, inside the window. */
#define DCM_MAX_PEAK_MA_BB 10000u

/**
 * DCM_MAX_PEAK_MA_BOOST — The same limit in boost.  Boost delivers at most
 *          L I_pk^2 V_out / (2 (V_out - V_in)) f: at 2.5 A and 24 V in that is
 *          8.8 W at 36 V, and at 36 V with no load the loop already sat at
 *          the ceiling and hunted at 1.7 kHz, 285 mV p-p (2026-10-12).
 *          4 A, as in buck-boost, is 22.6 W at 36 V and 15 W at 48 V ideal.
 * Units  : mA
 */
/* 2026-10-15: 10000 (from 4000): 48 V into 25 ohm is 92 W, about 90 W
 * ideal at 10 A with the real 2 V Q3 drop. */
#define DCM_MAX_PEAK_MA_BOOST 10000u

/**
 * DCM_ON_TIME_CEIL_NS — Longest computed on-time (PID ISR step 6b).  The
 *          CMP2 value written at start and on a mode change is still
 *          DCM_MAX_ON_TIME_NS until the first PID cycle.
 * DCM_WINDOW_MARGIN_NS — Slack left at the end of the period so the inductor
 *          current reaches zero before the next pulse (discontinuous mode).
 * Units  : ns
 */
#define DCM_ON_TIME_CEIL_NS  4000u
#define DCM_WINDOW_MARGIN_NS 300u

/** DCM_DIODE_DROP_MV — body-diode drop in the freewheel path, for the DCM
 *  on-time bound (PID ISR step 6b).  Units: mV. */
#define DCM_DIODE_DROP_MV 700u

/**
 * SETPOINT_SLEW_UP_MV_PER_CYCLE / SETPOINT_SLEW_DOWN_MV_PER_CYCLE — How fast
 *          the regulated setpoint follows a new target while running (PID
 *          ISR step 4a), rising and falling.
 * Units  : mV per PID cycle (20 kHz): 1 is 20 V/s, 4 is 80 V/s
 * Value  : 4u and 4u (2026-10-11, plans/epr-bringup.md).  5 -> 28 / 36 / 48 V
 *          takes 288 / 388 / 538 ms, inside the 750 ms EPR budget with room
 *          to settle, so EPR contracts negotiate straight from 5 V.
 * Purpose: Down, the output only falls as fast as the load drains it (DCM,
 *          no reverse flow yet), so it can trail the setpoint by volts.  The
 *          relative OVP is therefore held at the level a downward transition
 *          started from (regulator_ovp_ref_mv, OVP_HOLD_RELEASE_PCT) instead
 *          of following the falling setpoint; UVP still follows it.  Until
 *          2026-10-11 one 1 mV/cycle constant did both directions, because a
 *          fast step down (28 V to 20 V) put V_out over the relative OVP of
 *          the new target at once.
 */
#define SETPOINT_SLEW_UP_MV_PER_CYCLE   4u
#define SETPOINT_SLEW_DOWN_MV_PER_CYCLE 4u

/**
 * BUCK_BOOST_ENABLED — Use REGULATOR_MODE_BUCK_BOOST for setpoints near V_in.
 *          Q1 (TA1) and Q4 (TB2) pulse together for t_on = I_pk * L / V_in,
 *          then L1 freewheels from ground through Q2's and into the output
 *          through Q3's body diodes, so each pulse delivers L * I_pk^2 / 2
 *          at any V_out/V_in (discontinuous, non-synchronous).
 * BB_UP_PERMILLE / BB_DOWN_PERMILLE — Buck edge, as the setpoint over V_in
 *          (filtered), in permille: buck -> buck-boost over BB_UP_PERMILLE,
 *          back under BB_DOWN_PERMILLE (runtime regulator_bb_up_pm / _down_pm).
 *          A ratio because both sides of the edge are timing fractions of the
 *          period, whatever V_in is: buck CCM reaches V_in x max_on / T
 *          (4560 / 5000 = 0.912 at 200 kHz) and band CCM goes down to
 *          V_in x (1 - q2 / T) / (1 - min_on / T) (0.845 at CCM_BAND_Q2_NS 900).
 *          The edge sits in that overlap, under buck's reach by enough for
 *          the load's resistive drop and the loop's headroom, over band's
 *          entry (static assert below).  2026-12-11, 24.6 V in: millivolt
 *          offsets left no overlap.  V_in - 1.5 V (BB_BELOW_VIN_MV 2000)
 *          asked buck for 22.5-23 V over its 22.4 V reach (sag under load,
 *          PD messages lost at 22.5 V); V_in - 4.5 V put 21 V in buck-boost
 *          under band CCM's 22.65 V entry, and DCM buck-boost (2.26 A ceiling)
 *          collapsed at 36 W.
 * BB_ABOVE_VIN_MV — Boost edge: boost above V_in + BB_ABOVE_VIN_MV,
 *          BB_HYSTERESIS_MV on it.
 *          Above: 7000 since 2026-10-15 (3000 before).  DCM boost near V_in is
 *          limited by the period, not the peak: L1 must discharge within the
 *          window at V_out - V_in + Vd, so at 28 V from 24 V the charge is
 *          capped near 0.76 us (3.9 A, about 1.0 A out).  With 25 ohm on
 *          VBUS (1.12 A) 28 V collapsed in boost.  Buck-boost discharges at
 *          V_out + 2 Vd and carries about 1.2 A at 10 A peaks; boost from
 *          V_in + 7 V up has the window back (about 2.1 A at 36 V).
 *          REGULATOR_BOOST_FALLBACK_MV: boost hands back to buck-boost when
 *          V_out sags that far under the band's top edge.
 * Units  : boolean; mV
 */
#define BUCK_BOOST_ENABLED 1u
#define BB_UP_PERMILLE    880u
#define BB_DOWN_PERMILLE  865u
#define BB_ABOVE_VIN_MV   7000u
#define REGULATOR_BOOST_FALLBACK_MV 1500u
#define BB_HYSTERESIS_MV   500u
_Static_assert(BB_DOWN_PERMILLE < BB_UP_PERMILLE && BB_UP_PERMILLE < 1000u, "buck edge: down < up < V_in");

/**
 * VIN_FILTER_SHIFT — V_in low-pass for mode selection: filtered += (sample -
 *          filtered) >> shift per PID cycle.  5 is a 1.6 ms time constant;
 *          single V_in samples read up to 4 V off (run 36) until V_in became
 *          the median of three oversampled conversions (2026-10-12).
 */
#define VIN_FILTER_SHIFT 5u

/**
 * ADC_VD_SAMPLE_END_NS — Where in the switching period VD_MON's sample ends
 *          (ADC1 is triggered once per period by HRTIM master compare 1).
 *          4.85 us: after the pulse and inductor discharge at every point
 *          swept (they end by about 2.5 us), before the next period's Q2
 *          refresh edge at 0.
 * ADC_VD_SAMPLING_NS — The window VD_MON's result averages: 8 conversions
 *          of 6.5 + 12.5 ADC cycles at 42.5 MHz (PCLK/4), 3.58 us, so the
 *          result is the mean over 1.27 to 4.85 us of the period.
 * Units  : ns
 */
#define ADC_VD_SAMPLE_END_NS 4850u   /* master compare 1; not the ADC trigger since 2026-10-22 */
#define ADC_VD_SAMPLING_NS   3576u
#define ADC_TRIGGER_TICKS    HRTIM_NS_TO_TICKS(ADC_VD_SAMPLE_END_NS - ADC_VD_SAMPLING_NS)

/**
 * Timer-synchronized ADC scans (2026-10-22, adc_monitor.h): HRTIM ADC
 * trigger 1 on Timer C CMP4, once per switching period.
 * ADC_SYNC_DCM_END_NS     outside CCM the scan ends this long before the
 *                         period (at 200 kHz the trigger is at 3.6 us, the
 *                         V sample about 4.2 us: after the pulse and the
 *                         discharge, as ADC_VD_SAMPLE_END_NS was chosen)
 * ADC_SYNC_EDGE_GUARD_NS  the kept V sample starts, and the current sample
 *                         ends, at least this far from an interval's edges
 * ADC_SYNC_RING_NS        DCM: the ring after the discharge (2.4 MHz, node
 *                         capacitance with L1) is treated as lasting this
 *                         long; the gate capture of 2026-10-23 (20 V, 200 kHz)
 *                         shows it decaying over 1-1.5 us
 * Placement (regulator.c adc_sync_place): every PID cycle, the kept V sample
 * centered in the roomier of two quiet intervals, the current sample inside
 * it too.  CCM: Q1's and Q2's intervals.  DCM: the pulse after blanking,
 * and the discharge's end + ADC_SYNC_RING_NS to the period's end.
 * ADC_SYNC_DCM_END_NS     placement before the first PID cycle and at a
 *                         period change: the scan ends this long before the
 *                         period does
 */
#define ADC_SYNC_DCM_END_NS     50u
#define ADC_SYNC_EDGE_GUARD_NS  100u
#define ADC_SYNC_RING_NS        1200u

/**
 * AWD_FILTER_SAMPLES — Consecutive VD_MON samples (one per period) outside
 *          the skip window before skipping toggles (1 to 8), checked in the
 *          watchdog ISR against the DMA ring (the hardware AWDFILT does not
 *          work with a multi-channel scan, adc_monitor.h).  2 rejects a
 *          single bad sample at 5 us of lag.
 * VOUT_MEDIAN_SAMPLES — Samples in the trimmed mean V_out the PID uses
 *          (highest and lowest dropped).
 */
#define AWD_FILTER_SAMPLES  3u   /* 2 until 2026-10-22: single synchronized samples have outliers */
/* AWD_MAX_REJECTS_PER_TICK — AWD interrupts the software filter may reject in
 *          one PID period before the interrupt is masked until the next PID
 *          tick re-arms it.  2026-12-11: with VD_MON samples straddling the
 *          skip threshold (outliers mixed in) every conversion re-raised the
 *          flag and was rejected: the AWD ISR took 17 % of the CPU for 30 ms,
 *          on top of the PID ISR, the PD policy task got none and the sink
 *          Hard Reset the PPS keep-alive (bench/results/2026-12-11/vbus-log).
 *          A real crossing passes the filter on its 3rd sample: within this
 *          tick if it starts early in it, else on the next tick's re-arm.
 *          0 = no cap.  Default 0 from 2026-12-12 (2 before): the cap sweep
 *          (bench/results/2026-12-12, release_071700) gave the lowest release
 *          overshoot and loaded ripple at 0 (15 W: 0.31-0.36 V, 0.46 V p-p vs
 *          0.87-0.89 V, 1.58 V at 2), at a longer PID ISR worst case (46 us). */
#define AWD_MAX_REJECTS_PER_TICK 0u
#define VOUT_MEDIAN_SAMPLES 9u

/**
 * DCM_REFRESH_DEADTIME_NS — Gap between the low-side refresh pulse and the
 * high-side charge pulse on the same leg while SYNC_RECT_ENABLED is 0.
 * Units  : ns
 * Purpose: With dead-time insertion off on Timer A (its two outputs are
 *          programmed separately, see hrtim_configure_compare_registers)
 *          this is the only thing keeping Q1 and Q2 from overlapping.
 *          Both edges are HRTIM compare events, so the gap is exact to a
 *          tick plus driver skew; 50 ns is several times the EPC2302
 *          switching times.
 */
#define DCM_REFRESH_DEADTIME_NS    50u
#define DCM_REFRESH_DEADTIME_TICKS HRTIM_NS_TO_TICKS(DCM_REFRESH_DEADTIME_NS)

/**
 * DCM_PULSE_START_TICKS — Timer A CMP4: where the buck charge pulse starts
 * (the end of the refresh pulse plus the gap).  Timer A CMP1 (blanking end)
 * and CMP2 (backstop) are offset by the same amount in regulator.c.
 */
#define DCM_PULSE_START_TICKS (BOOTSTRAP_REFRESH_TICKS + DCM_REFRESH_DEADTIME_TICKS)

/**
 * DCM_MAX_ON_TIME_NS — Charge-pulse length cap while SYNC_RECT_ENABLED is 0.
 * Units  : ns
 * Purpose: The CMP2 backstop is the only on-time limit that has been seen
 *          to act; the peak-current comparator has not yet been observed
 *          ending a pulse (IL_MON has not been on a scope channel).  It
 *          therefore sets the converter's authority.  Run 21 (2026-09-28,
 *          24 V in, 33 ohm load, 5 V target) ran 406 ns pulses every
 *          period with 8 percent skipped, the PID output saturated at
 *          PID_OUTPUT_MAX, and V_out held at 4.79 V on the scope: 400 ns
 *          delivers about 0.8 uC per pulse into the output (145 mA at
 *          200 kHz), not the 1.25 uC the ideal ramp predicts, and could not
 *          reach 5 V.  Charge per pulse scales about as the square of the
 *          on-time, so 600 ns is about 1.8 uC (360 mA at 5 V) at about
 *          2.5 A peak in L1 (IHLP-6767 4.7 uH) and Q1.  Run 6 (2026-09-27,
 *          no load) had seen 1.1 to 1.5 us pulses at 6 A peak overshoot
 *          the setpoint; those ran before the Q1 bootstrap starvation
 *          (see SYNC_RECT_ENABLED) was understood, so they say nothing
 *          about the comparator.
 */
#define DCM_MAX_ON_TIME_NS 600u

/**
 * DCM_MIN_ON_TIME_NS — Shortest charge pulse the firmware will command while
 *                      SYNC_RECT_ENABLED is 0.
 * Units  : ns
 * Purpose: The PID ISR sets Timer A CMP2 (the TA1 reset) each PID period
 *          from its peak-current command through t_on = I_pk * L /
 *          (V_in - V_out) (regulator.c, "Predicted on-time").  Below the
 *          blanking window (HRTIM_BLANKING_NS_BUCK) the comparator could not
 *          act anyway, and a shorter pulse than the gate drivers resolve
 *          is not a smaller pulse, so the command floors here and pulse
 *          skipping handles anything lighter.  Why the on-time is computed
 *          at all: runs 22 and 26 (2026-09-28, 24 V in, 33 ohm load) ran
 *          every pulse to the CMP2 backstop with DAC thresholds of 3 V and
 *          280 mV alike, while run 25 with a 21 mV threshold trimmed pulses
 *          to almost nothing.  The comparator path therefore works only for
 *          thresholds below roughly 150 mV (0.6 A); IL_MON has not been on a
 *          scope channel, so whether the INA281 output is slow, filtered or
 *          clipped before PA1 is open.
 */
#define DCM_MIN_ON_TIME_NS 100u

/**
 * PULSE_SKIP_ABOVE_MV — How far above the setpoint pulse skipping engages
 *                       while SYNC_RECT_ENABLED is 0.
 * Units  : mV above the effective (soft-start) setpoint
 * Purpose: In DCM the smallest pulse the modulator can make still moves
 *          V_out, so at no load the only way down is to make no pulse; the
 *          Timer A period ISR skips pulses while the V_out estimate is above
 *          setpoint + this (SKIP_HYSTERESIS_RAW below it to
 *          resume).  Skipping is the guard for that case only.  The PID owns
 *          the setpoint through the peak-current DAC.  With the skip band
 *          at the setpoint itself (runs 7 to 22) the estimate hovered just
 *          under the setpoint, the PID saw a small positive error for ever
 *          and railed at PID_OUTPUT_MAX, every pulse ran to the CMP2
 *          backstop, and the converter was a burst-mode hysteretic loop
 *          (run 22, 2026-09-28, 33 ohm load: 0.6 V ripple at 5 V, 57
 *          percent of periods skipped).  200 mV is about two full buck
 *          pulses at 5 V.  It was 4 percent until run 37 (2026-09-28, boost
 *          24 V to 28 V, no load): there 4 percent is 1.12 V, a boost pulse
 *          moves V_out only a few mV, and V_out sat at the skip threshold,
 *          29.1 V, with the PID at its floor.  The band is set by what one
 *          pulse does, which does not scale with the setpoint, so it is in
 *          mV.  Must stay under the relative OVP margin at SETPOINT_MIN_MV
 *          (asserted after OVP_RELATIVE_PCT).
 */
#define PULSE_SKIP_ABOVE_MV 200u

/** SKIP_ABOVE_PERMILLE_DEFAULT — The skip band's proportional part, per mille
 *  of the setpoint (regulator_skip_above_permille, runtime); the band is the
 *  larger of this and PULSE_SKIP_ABOVE_MV.  Must stay under OVP_RELATIVE_PCT. */
#define SKIP_ABOVE_PERMILLE_DEFAULT 15u

/**
 * MAX_DUTY_CYCLE_PCT — Maximum allowed charge-phase duty cycle.
 * Units  : percent of switching period
 * Derive : 85 % leaves ~750 ns at 200 kHz for the discharge phase and
 *          bootstrap refresh (≥200 ns).  Constraint: backstop_counts ≤
 *          period − refresh_ticks. 85 % × 27200 = 23120; 27200 − 1088 =
 *          26112 → 23120 < 26112 ✓  (§10.3)
 * Range  : [50, 96]
 */
/* 85 until run 4 (2026-09-27): the current sense is unidirectional, so
 * once the inductor current is negative the comparator never trips and the
 * charge phase runs to this backstop; 4.25 us at 4 A/us put 10 V on the
 * output before the software OVP saw it.  50 (the lowest the assert below
 * allows) halves that.  Buck at 24 V in needs 21 % for 5 V out.        */
#define MAX_DUTY_CYCLE_PCT 50u

_Static_assert(MAX_DUTY_CYCLE_PCT >= 50u && MAX_DUTY_CYCLE_PCT <= 96u,
               "MAX_DUTY_CYCLE_PCT out of valid range [50, 96]");

/**
 * MAX_ON_TIME_COUNTS — HRTIM Compare 2 value for hardware backstop.
 * Units  : HRTIM timer counts
 * Derive : HRTIM_PERIOD_COUNTS × MAX_DUTY_CYCLE_PCT / 100. (§10.3)
 *          27200 × 85 / 100 = 23120 counts at 200 kHz.
 * Purpose: Hardware Compare 2 match ends the charge phase if COMP1 (EEV4)
 *          has not fired by this point in the period.  Prevents unbounded
 *          inductor current ramp when COMP1 is inactive.
 * Compare: CMP2xR on both Timer A (buck active) and Timer B (boost active).
 */
#if SYNC_RECT_ENABLED
#define MAX_ON_TIME_COUNTS ((HRTIM_PERIOD_COUNTS) * (MAX_DUTY_CYCLE_PCT) / 100u)
#else
#define MAX_ON_TIME_COUNTS HRTIM_NS_TO_TICKS(DCM_MAX_ON_TIME_NS)
#endif

_Static_assert(BOOTSTRAP_REFRESH_TICKS <
               (HRTIM_PERIOD_COUNTS - MAX_ON_TIME_COUNTS),
               "BOOTSTRAP_REFRESH_TICKS must not overlap active switching phase");

_Static_assert(DCM_PULSE_START_TICKS + MAX_ON_TIME_COUNTS + DCM_REFRESH_DEADTIME_TICKS <
               HRTIM_PERIOD_COUNTS,
               "DCM charge pulse must end before the next refresh pulse");

/* =========================================================================
 * SECTION 6b: BUCK FORCED CCM AND 400 kHz BUCK (2026-10-20,
 *             plans/ccm-buck-50w.md)
 * =========================================================================*/

/**
 * Buck switching frequency.  regulator_buck_fsw_khz (runtime, 200 or 400,
 * BUCK_FSW_KHZ_DEFAULT at boot) applies only while regulator_ccm_enable is
 * set when buck is entered (regulator_start, a mode change): the DCM
 * ceiling halves at 400 kHz (20 V: 0.54 A against the 25 ohm's 0.8 A), so a
 * build with CCM off behaves exactly as at 200 kHz.  Boost and buck-boost
 * stay at HRTIM_SWITCHING_FREQ_HZ (DCM, energy per pulse).  The period
 * changes only with the outputs off, and every counter (master included) is
 * then reset together, so the ADC trigger keeps its place.
 * Why 400 kHz (plans/scripts/ccm_buck.py --loss): at 9-15 V / 3 A the
 * 200 kHz ripple is 6 A p-p and the valley sits at 0 A, on the CCM
 * boundary; at 400 kHz it is 3 A p-p, valley +1.5 A, peak 4.5 A.  The cost
 * is about 0.15 W at 20 V / 2.5 A (98.1 against 98.4 %, model).
 * 200 kHz since 2026-11-03 (plans/regulation-strategy.md 3.2): duty ceiling
 * 0.93 against 0.86 (buck CCM to ~23 V from 24.9 V), lower loss in the
 * model, and the widened handback rule removed the 0.4/s exits at 200 kHz.
 */
#define BUCK_FSW_KHZ_DEFAULT 200u
#define BUCK_PERIOD_COUNTS_400 ((uint32_t)(HRTIM_PRESCALER_MUL * (SYSCLK_HZ / 400000UL)))
_Static_assert(HRTIM_PERIOD_COUNTS == 2u * BUCK_PERIOD_COUNTS_400,
               "the 400 kHz buck period must divide the master (ADC trigger) period");
_Static_assert(DCM_PULSE_START_TICKS + MAX_ON_TIME_COUNTS + DCM_REFRESH_DEADTIME_TICKS <
               BUCK_PERIOD_COUNTS_400, "DCM pulse must fit the 400 kHz period");
_Static_assert(SYSCLK_HZ / 1000000UL * HRTIM_PRESCALER_MUL == 5440u,
               "buck_ccm.h BUCK_CCM_TICKS_PER_US assumes 170 MHz x 32");

/**
 * CCM_ENABLE_DEFAULT — regulator_ccm_enable at boot (runtime switch).  0:
 *          the build behaves as the DCM firmware; 1: CCM by load (enter
 *          and exit thresholds below); CCM_ENABLE_FORCED (2): CCM whenever
 *          the buck runs with the output connected, whatever the load (first
 *          light at a few watts; no light-load exit, so no down-ramps at no
 *          load: the inductor current then goes negative on average).  Set
 *          it while IDLE so buck starts at regulator_buck_fsw_khz.
 *
 * Buck forced CCM (Core/Src/buck_ccm.c): Q1/Q2 complementary with
 * CCM_DEADTIME_NS, Q3 held on, Q4 refreshing Q3's bootstrap once every
 * CCM_REFRESH_INTERVAL_NS (Timer B's period in CCM) for CCM_REFRESH_NS,
 * inside Q2's on-time.  Duty is voltage mode with V_in feedforward and an
 * integral trim at the PID rate:
 *   t_on = T (V_ref (1 - r) + u) / V_in,  u += CCM_KI e dt
 * so the inductor is a voltage-defined source and a load step rings the
 * L1-C network (dip about dI sqrt(L/C)) instead of waiting for the loop:
 * plans/scripts/ccm_buck.py --steps puts 0.8 -> 2.5 A at 20 V at -0.98 V
 * (inside vSrcValid) where the DCM current loop dips volts.
 *
 * CCM_KI_DEFAULT         [1/s] crossover 2 pi 500 Hz; integral only: kp
 *                        0.2 crossed again near 7 kHz with the bench-side
 *                        ceramics in the loop (ccm_buck.py --loop)
 * CCM_U_MIN_MV/MAX_MV    integrator range (the losses the feedforward
 *                        misses: IR drop, dead time)
 * CCM_DEADTIME_NS_*      runtime regulator_ccm_deadtime_ns, clamped to
 *                        [MIN, MAX]
 * CCM_REFRESH_NS_*       runtime regulator_ccm_refresh_ns (Q4 on) and
 *                        regulator_ccm_refresh_interval_ns (Timer B period,
 *                        a multiple of the switching period; 0 = every
 *                        period).  Q1's turn-on moves to max(250 ns,
 *                        refresh + 2 dt + CCM_PULSE_GUARD_NS) so the
 *                        refresh always ends inside Q2's on-time.
 *                        2026-10-20 bench, 9 V forced CCM at 200 kHz with
 *                        150 ns every 10 us: Q3 dropped out once per PID
 *                        cycle for ~10 us (driver UVLO suspected), SW2
 *                        averaged 0.47 V under V_out, and VBUS carried a
 *                        190 mV 20 kHz line.  2026-11-02, 20 V forced CCM
 *                        at 400 kHz into 25.3 ohm: Q3's V_gs before a
 *                        refresh is 2.90 / 3.17 / 3.57 V at 150 / 200 /
 *                        300 ns every 5 us (droop 30-45 mV/us between
 *                        refreshes); Q3 dropped out at 2.2-2.6 V.  300 ns
 *                        keeps about 1 V of margin; the longest Q1 pulse
 *                        becomes 2060 ns (20 V needed 1874 ns)
 * CCM_MIN_ON_NS          shortest Q1 pulse (comparator blanking 100 ns)
 * CCM_MIN_Q2_END_NS      Q2 on at least this long before the period ends
 *                        (> dead time: Q3 turns off one dead time early)
 * CCM_ENTER_PCT          enter when the DCM command reaches this share of
 *                        the DCM ceiling (step 5)
 * CCM_EXIT_PCT           leave when regulator_ccm_i_avg_ma (CCM's current,
 *                        below) falls under this share of the DCM
 *                        ceiling, after CCM_MIN_DWELL
 * CCM_REENTRY_HOLD       PID cycles after an exit before CCM may return;
 *                        short, because the DCM ceiling at 400 kHz is below
 *                        the load that put the buck into CCM
 * CCM_OVER_BAND_CYCLES   leave for DCM when V_out is over the pulse-skip band
 *                        (step 7b) this many PID cycles: CCM has no clamp
 *                        above the setpoint, DCM's skipping is one.  At 5 V
 *                        the relative OVP is only 0.5 V away (2026-10-20,
 *                        400 kHz forced CCM: 5.0 -> 5.9 V in ~300 us after
 *                        the output switch closed, SW_OVP).  CCM comes back
 *                        CCM_REENTRY_HOLD later, bumpless
 * CCM_SWITCH_SETTLE      CCM waits this long after the output switch closes
 * CCM_ENTRY_GRACE        after an entry the over-band margin is doubled
 *                        while the integrator settles.  Entry starts from
 *                        the integrator value CCM last ran with (shifted to
 *                        the measured V_out): 2026-10-20, 400 kHz, after
 *                        the 20 -> 15 and 15 -> 9 V ramps a formula start
 *                        missed the light-load offset (-0.3 to -0.46 V),
 *                        each entry overshot the band, ~7700 handovers
 * CCM_U0_*               that value is kept per setpoint band across
 *                        starts (scaled by V_ref within a band) and tagged
 *                        with the period it ran at.  The first entry in a
 *                        band starts from -(CCM_U0_PERMILLE V_ref +
 *                        CCM_U0_MV), the fit to the integrator measured at
 *                        400 kHz into 25.3 ohm (2026-10-21/23: -0.18 /
 *                        -0.23 / -0.33 / -0.42 V at 5 / 9 / 15 / 20 V).
 *                        The formula start (I R + 2 V_sd dt / T, about
 *                        +0.04 V) latched SW_OVP at the first 5 V entry
 *                        after a start, 5.05 -> 5.74 V in 160 us (bench
 *                        2026-10-23; host model: +0.42 V, +0.01 V with
 *                        the fit).  At heavy load the fit is low: the
 *                        entry undershoots, the safe side
 * CCM_VIN_RISE_MV        leave if V_in rises this far over its value at
 *                        entry: the bench supply cannot sink current
 * CCM_OCP_MA_DEFAULT     regulator_ccm_ocp_ma: regulator_ccm_i_avg_ma above it
 *                        for CCM_OCP_CYCLES latches SW_OCP.  The backstop
 *                        behind the current limit, so above it by the
 *                        limit's transient: a 2 -> 4 A step into a 3 A
 *                        limit at 20 V settles in 25 ms (host test), and
 *                        5 A is the 100 W rating (peak 5.9 A at 400 kHz,
 *                        under the 9 A comparator).  Until 2026-10-21 it
 *                        was 3.3 A on a single IL_MON conversion per PID
 *                        cycle, which read nothing usable in CCM
 * CCM_ILIM_MA_DEFAULT    regulator_ccm_ilim_ma, the current limit (0: off),
 *                        on CCM's current (CCM_ILIM_SRC_DEFAULT), in CCM
 *                        and, since 2026-11-06, DCM (regulator.c step 5d).
 *                        buck_ccm.h: the loop tracks min(V_ref, v_lim),
 *                        v_lim += kl (I_lim - I) dt; in CCM the voltage
 *                        integrator is held while it limits
 * CCM_ILIM_KL_DEFAULT    regulator_ccm_ilim_kl [V/(A s)]: the loop gain is
 *                        kl / the load's incremental resistance, so it is
 *                        set for a battery behind the output switch (45
 *                        mOhm with 10 mOhm in the pack: 0.45 per PID cycle;
 *                        800 rang there in the host test, 400 is 2x under).
 *                        Into 25.3 ohm the fold then has a 63 ms time
 *                        constant (0.79 -> 0.5 A settles in about 90 ms)
 * CCM_ILIM_KL_CCM_DEFAULT regulator_ccm_ilim_kl_ccm, kl while CCM runs
 *                        (CCM_ILIM_KL_DEFAULT is DCM's, whose loop gain is
 *                        kl kp / (1 + kp R), about 30x lower into the
 *                        pack).  In CCM the gain is kl / R with the newest
 *                        ID_MON scan's 0.34 ms lag: in the host model
 *                        (test_ilim_lag, L1 and C_int at their values)
 *                        400 holds down to 0.08 ohm and oscillates at
 *                        0.05; 100 holds down to 0.05 ohm.
 *                        The bench path is about 0.13 ohm incremental
 *                        (2026-11-09: +300 mV 2.69 A, +500 mV about 4.2 A).
 *                        Into 25.3 ohm in CCM the fold is then 4 rad/s
 * CCM_ILIM_SLEW_MA_MS_DEFAULT regulator_ccm_ilim_slew_ma_ms [mA/ms = A/s],
 *                        0 off: at a CCM entry with the limit engaged
 *                        (buck_ccm_limit_from), the limit starts at the
 *                        measured current and rises at this rate to
 *                        regulator_ccm_ilim_ma, with the voltage integrator
 *                        running meanwhile (buck_ccm_limit_slew_from).  A
 *                        5 A forced entry into the 8S pack tripped SW_OCP
 *                        (bench 2026-11-12, 7.4 ms in): over milliseconds the
 *                        pack path is stiff (0.03-0.04 ohm in the
 *                        board-fitted host model), where kl 100 against the
 *                        newest scan's lag overran 1.1 -> 5 A to 6.3-6.7 A.
 *                        At 50 A/s (78 ms from 1.1 to 5 A) the model peaks
 *                        under 5.1 A for paths 0.01-0.30 ohm, ceramics only
 *                        (test_boost_entry_slew).  Battery build only: in
 *                        PD a step into the limit would otherwise fold to
 *                        the entry current first
 * CCM_ENTRY_BLIND_DEFAULT regulator_ccm_entry_blind [PID cycles], 0 off: for
 *                        this long after a CCM entry the duty is the entry's
 *                        guess (V_out at the entry plus u0) with only the V_in
 *                        feedforward live; u and v_lim hold, and no V_out
 *                        reading reaches the law (buck_ccm_blind_begin).  Then
 *                        the limit is re-seated on CCM's readings and u takes
 *                        up the difference (bumpless, buck_ccm_blind_end); an
 *                        ID_MON reading CCM_BLIND_GUARD_MA over the larger of
 *                        the limit and the entry's current ends it early.  Why: a
 *                        5 A entry's readings moved across the mode change
 *                        (VD_MON +0.3 V in 0.1 ms) and the closed loop chased
 *                        them (current ~0 A for 8 ms, then a ring; bench
 *                        2026-11-13 README section 10); the load cannot move
 *                        much in a millisecond.  20 (1 ms) covers ADC2's first
 *                        whole ID_MON scan in CCM (every 0.56 ms).  Host model
 *                        (test_boost_entry_blind): reading jumps of -0.3..+0.3 V
 *                        and a guess 0.1 V off either way stay within 0.05 A
 *                        over the limit and 0.26 A under the entry current
 * CCM_KIND_SWITCH_DEFAULT regulator_ccm_kind_switch: 1 hands a running CCM
 *                        straight to the next kind on the way up (2026-11-14):
 *                        buck -> band or boost at the buck -> buck-boost mode
 *                        change, band -> boost at boost's floor.  No CCM exit
 *                        and no DCM in between.  Band <-> boost keep u (the
 *                        same law, n in output volts); buck -> band / boost
 *                        starts from an entry's guess (u0) with the entry's
 *                        open-loop window.  Why: each of those changes went
 *                        CCM -> ~1 ms DCM -> CCM, and V_out fell 1.2-1.9 V in
 *                        the DCM (3.6 V in forced CCM), then stepped up at
 *                        the re-entry (bench 2026-11-13 README, resistor
 *                        suite).  Only with the same switching period and a
 *                        buck refresh interval of one period; anything else,
 *                        and every downward change, exits as before.
 *                        0: as before.
 * CCM_DOWN_DEFAULT       regulator_ccm_down: 1 keeps CCM through a falling
 *                        setpoint (no RAMP_DOWN exit) and hands it down kind
 *                        by kind (2026-11-14): boost -> band keeps u; band ->
 *                        buck changes the mode in place, puts back buck's
 *                        Timer A / B sources and starts from an entry's u0
 *                        under the open-loop window.  A switch fires when the
 *                        law's reference passes the kind's threshold, or when
 *                        the kind sits at its shortest pulse with V_out over
 *                        the reference for CCM_FLOOR_CYCLES.  Why: down-ramps
 *                        left CCM for DCM, which carries less at high V_out
 *                        (33 V DCM-only stops at 30.4 V at 1.2 A): 33 -> 12 V
 *                        fell 2.7 V under the reference, 28 -> 20 V 0.9 V
 *                        (bench 2026-11-14).  The exit dates from 2026-10-20
 *                        (16 exits / re-entries on a 20 -> 15 V forced ramp,
 *                        before entries were bumpless).  VIN_RISE and the
 *                        light-load exit still apply.  0: as before.
 * CCM_FLOOR_CYCLES       PID cycles at the shortest pulse with V_out over the
 *                        reference before a downward switch
 * CCM_ILIM_FAST_DEFAULT  regulator_ccm_ilim_fast: 1, the limit reads ID_MON's
 *                        newest ADC2 scan (about 0.34 ms behind), not the
 *                        8-scan mean (about 2.3 ms): with the mean the CCM
 *                        limit into the pack oscillated at a 10 ms period
 *                        until SW_VIN_RISE (bench 2026-11-09 section 15).
 *                        The kl note above assumed no measurement lag
 * CCM_ILIM_SRC_DEFAULT   regulator_ccm_ilim_src, CCM's current for the
 *                        limit, SW_OCP and the light-load exit: 1 ID_MON
 *                        (output shunt R6, after regulator_id_gain_permille
 *                        and _offset_ma), 0 IL_MON (after the IL gain,
 *                        offset and clipping correction; IL_MON is not
 *                        converted since 2026-10-22, so 0 reads 0 A).  Bench 2026-10-21,
 *                        forced CCM at 400 kHz into 25.3 ohm, 5-20 V: ID_MON
 *                        read 1.050 x V/R + 24 mA (the QT Py's idle draw is
 *                        in the offset), IL_MON 0.35-0.84 x and nonlinear
 *                        (1.22 x the clipped-triangle mean - 0.33 A).  ID_MON
 *                        reads to 5.5 A (ADC_ID_FULL_SCALE_MA), and sees the
 *                        output, not L1 (the board ceramics are before it)
 * ID_GAIN_PERMILLE_DEFAULT  regulator_id_gain_permille and
 * ID_OFFSET_MA_DEFAULT      regulator_id_offset_ma: I = raw x gain + offset.
 *                        Bench 2026-11-09 (bench/results/2026-11-09
 *                        sections 7-8), DCM at 200 kHz into a 4S pack at
 *                        15.5 V against an ammeter: 0.991 and +4 mA, within
 *                        1.2 mA from 0.25 to 1 A.  The 2026-11-06 fit
 *                        (1.059 / -54 mA, against V/R into 25.3 ohm, 5-21 V)
 *                        read 38-48 mA low on the ammeter at 0.15-0.29 A
 *                        No CCM correction: into 25.3 ohm (2026-11-06) buck
 *                        CCM read up to 167 mA under DCM, and a table by
 *                        duty added it back; into a 4S pack (2026-11-09
 *                        section 14) CCM read right on the ammeter without
 *                        it (2.695 / 2.605 A against 2694 / 2618 mA, D 0.65)
 *                        and the table put it 158 mA high.  Dan: the pack's
 *                        low impedance likely smooths switching noise that
 *                        coupled into the reading (not checked).
 * CCM_HANDOVER_DEFAULT   regulator_ccm_handover: 1 puts L1 on the steady
 *                        ripple in one period at a buck CCM entry and back
 *                        to 0 A at an exit (buck_ccm.h, CCM handover), and
 *                        the exit's DCM restart at the measured load
 *                        (no 30 % floor) plus what DCM's command runs
 *                        above it (CCM_EXIT_DCM_ADD_*); 0 as before
 *                        2026-11-06
 * CCM_HANDOVER_VFW_MV    The freewheel drop (Q2, Q3) in the handover's
 *                        valley estimate: 0.8 V puts it within 0.05 A of
 *                        the valleys measured at 9 / 15 / 20 V (bench
 *                        2026-11-06, 25.3 ohm; 0 V left it 0.09-0.20 A
 *                        shallow; SW1 sits at -0.6..-0.9 V while Q2 is on)
 * CCM_EXIT_DCM_ADD_*     Steady DCM's I_cmd runs above the load (its model
 *                        has no diode drops): 169 mA at 5 V to 71-83 mA at
 *                        15-20 V (bench 2026-11-06, 25.3 ohm, 24.4 V in).
 *                        A handover exit restarts DCM at CCM's current
 *                        plus this, learned at the entry (I_cmd - the
 *                        measured current) when the setpoint has not moved
 *                        since, else this table by V_out
 * CCM_PEAK_MA_DEFAULT    regulator_ccm_peak_ma: the peak comparator's
 *                        threshold (COMP1 -> EEV4 ends Q1) while in CCM;
 *                        0 keeps the 9 A backstop.  A per-period bound is
 *                        the only thing that reaches the L1-C ring of a
 *                        capacitive dump (the PID-rate limit cannot): the
 *                        host test's switch-pulse 20 ms at 20 V peaks at
 *                        23.2 V (bench 22.9 V, SW_OVP at 22 V) unbounded,
 *                        21.5 V with L1 held to 3 A average, 20.8 V at
 *                        2 A.  The threshold is a peak: average + ripple/2.
 *                        Off by default: when it ends a pulse, Q2 still
 *                        waits for its programmed edge (Q2's reverse
 *                        conduction carries L1 until then), and on the
 *                        bench (2026-10-21, 3500 mA) the switch-pulse
 *                        reconnect then recharged the VBUS side too slowly:
 *                        V_out 20 -> 10 V in 150 us, SW_UVP.  The VBUS-side
 *                        capacitance is far above the model's 8 uF
 * CCM_MODE_SETTLE        a mode change while in CCM first leaves CCM, then
 *                        waits this many PID cycles in DCM: cutting all
 *                        four gates with amps in L1 latched HW_FLT1 at the
 *                        buck -> buck-boost handover (2026-10-20, 22.5 V)
 * Down-ramps run in DCM: CCM leaves when the target drops below the
 *                        commanded setpoint and re-enters once the ramp is
 *                        done and V_out is not above the setpoint by more
 *                        than half the skip band (one-sided: a sag is
 *                        exactly when CCM is needed; 400 kHz DCM carries
 *                        only 0.54 A at 20 V).
 *                        2026-10-20, 20 -> 15 V forced CCM at 200 kHz into
 *                        25 ohm: 16 entries and exits in one ramp, a
 *                        re-entry at V_out 18.8 V against 15 V stepped the
 *                        duty, VBUS rang 14.6 -> 17.6 V and tripped SW_OVP.
 *                        Entry is bumpless: the integrator starts where
 *                        the duty reproduces the measured V_out.
 * CCM_DUTY_*             CCM enters while V_in x the longest duty reaches
 *                        the setpoint (400 kHz: 20.7 V at 24 V in) and
 *                        leaves after CCM_DUTY_CLAMP_CYCLES at the longest
 *                        pulse.  2026-10-20: a 92 / 96 % guard kept 20 V
 *                        (duty 0.82 measured, maximum 0.864) out of CCM at
 *                        400 kHz, where DCM carries only 0.54 A
 */
/* 2026-12-17: off with a 1 uH L1 (INDUCTOR_VALUE_NH < 2000): the ripple at 200 kHz is
 * 12-24 A p-p, past the 12 A COMP1 backstop and IL_MON's +-16 A range. */
#ifndef CCM_ENABLE_DEFAULT
#if INDUCTOR_VALUE_NH < 2000u
#define CCM_ENABLE_DEFAULT       0u
#else
#define CCM_ENABLE_DEFAULT       1u      /* auto: CCM where the model says it wins (2026-11-03) */
#endif
#endif
#define CCM_ENABLE_FORCED        2u
#define CCM_KI_DEFAULT           3142.0f
#define CCM_KP_DEFAULT           0.0f
#define CCM_U_MIN_MV             (-1000)
#define CCM_U_MAX_MV             2000
#define CCM_DEADTIME_NS_DEFAULT  20u
#define CCM_DEADTIME_NS_MIN      10u
#define CCM_DEADTIME_NS_MAX      40u
#define CCM_REFRESH_NS           300u    /* default of regulator_ccm_refresh_ns */
#define CCM_REFRESH_NS_MIN       100u
#define CCM_REFRESH_NS_MAX       600u
#define CCM_REFRESH_INTERVAL_NS  5000u   /* default of regulator_ccm_refresh_interval_ns */
#define CCM_PULSE_GUARD_NS       20u     /* Q3 back on -> Q2 off margin (pulse start moves) */
#define CCM_MIN_ON_NS            100u
#define CCM_MIN_Q2_END_NS        60u
#define CCM_ENTER_PCT            85u
#define CCM_EXIT_PCT             50u
#define CCM_MIN_DWELL            400u    /* 20 ms at 20 kHz */
#define CCM_REENTRY_HOLD         20u     /* 1 ms: DCM cannot carry the load long */
#define CCM_OVER_BAND_CYCLES     20u     /* 1 ms over the band: DCM (skipping) clamps it.  Was 2 cycles over the
                                            skip band: single VD_MON outliers (+1.2 V at 28 V, 2026-11-03) and the
                                            200 kHz spread handed back 0.4/s (plans/regulation-strategy.md 3.4) */
#define CCM_OVER_BAND_PCT        3u      /* band: max(this % of V_ref, CCM_OVER_BAND_MIN_MV, the skip band) */
#define CCM_OVER_BAND_MIN_MV     400u
/* CCM_OV_CUT_* — CCM over-voltage cut (2026-12-13), boost CCM only (2026-12-14).  In CCM the ADC
 *          watchdog's window is [0, setpoint + the over band] (the band above, its 1x), and
 *          when the trimmed mean of the newest CCM_OV_CUT_SAMPLES VD_MON samples (one per period,
 *          5 us at 200 kHz; highest and lowest dropped) is over it, the ISR turns off the pulse-skip
 *          outputs at once (skip_outputs: Q4 and the Q3 rectifier): L1 then empties through Q3's body diode and nothing reverses.  The next
 *          PID tick leaves CCM (REGULATOR_CCM_EXIT_OV_CUT) into DCM, already skipping.
 *          Why: a boost CCM load release keeps the duty law's delivery for a whole PID tick; from
 *          58 W at 20 V, 11 V in, that is ~2.9 A into ~50 uF, ~2.9 V per 50 us tick: VBUS 19.2 ->
 *          22.0-22.35 V within one 123 us ring sample and SW_OVP (bench/results/2026-12-12 run3,
 *          2026-12-13 run4, AWD cap 2 and 0).  Estimate at that release: the cut at +600 mV, ~2.5
 *          samples of trimmed-mean lag (+0.75 V) and L1's energy (4.7 uH, 5 A: +0.14 V) is ~21.5 V.
 *          Buck-boost CCM has no cut since 2026-12-14: VD_MON reads ~0.7 V high there (24 V in, 28 V
 *          out: 196 false cuts, 4 V p-p, load vin_sag; bench/results/2026-12-14/ccm-ov-cut).
 *          Buck CCM keeps no cut: there skip_outputs leaves Q2's rectifier on (negative current);
 *          mode 3 has its own skip (regulator_pcmc_de_ov_skip_enable).
 *          Live: regulator_ccm_ov_cut_enable, regulator_ccm_ov_cut_samples. */
#define CCM_OV_CUT_ENABLE_DEFAULT 1u
#define CCM_OV_CUT_SAMPLES       6u      /* 3..8, trimmed-mean window.  Was 2 consecutive samples over: in 15 V
                                            buck-boost CCM VD_MON noise cut 12 times (2026-12-13 run5, one at
                                            15.92 V, sink <= 14.94 V), each a dip to DCM and at 20 W a 3 V sag.
                                            6 = mean of the middle 4, ~2.5 samples (12 us) of lag on a ramp. */
#define CCM_SWITCH_SETTLE       400u    /* PID cycles (20 ms) after the output switch closes */
#define CCM_ENTRY_GRACE          100u    /* PID cycles (5 ms) with twice the over-band margin */
#define CCM_VIN_RISE_MV          2000u
#define CCM_U0_PERMILLE          16u     /* first entry in a band: u0 = -(16 per mille V_ref + 100 mV) */
#define CCM_U0_MV                100u
#define CCM_U0_BANDS             4u
#define CCM_U0_BAND_MV           { 7000u, 12000u, 17500u }   /* 5 / 9 / 15 / 20 V and the PPS between */
/* Both builds: ID_MON's full scale, regulator_ccm_ocp_fs_ma (about 5.3 A).  The battery load since
 * 2026-11-12; the PD build since 2026-12-08, when the 28 V EPR PDO's 5 A became the current limit
 * (pd_vbus.c fixed_ilim, user's call): 5000 mA would latch at the limit itself.  Until then 5000. */
#define CCM_OCP_MA_DEFAULT       CCM_OCP_MA_FULL_SCALE
#if defined(BATTERY_LOAD) && (BATTERY_LOAD)
#define CCM_ILIM_MA_DEFAULT      500u    /* battery load: what the pack takes until `bu battery` sets it */
#else
#define CCM_ILIM_MA_DEFAULT      3000u   /* the PDO current; 0 = off */
#endif
#define CCM_ILIM_KL_DEFAULT      400.0f  /* [V/(A s)], DCM */
#define CCM_ILIM_KL_CCM_DEFAULT  100.0f  /* [V/(A s)], CCM */
#define CCM_BLIND_GUARD_MA       500u    /* the window ends early once ID_MON is this far over max(limit, entry) */
#define CCM_ENTRY_BLIND_DEFAULT  20u     /* 1 ms open-loop at a CCM entry (battery load 2026-11-13; PD from 2026-11-15, not yet run with a PD sink) */
#define CCM_DOWN_DEFAULT         1u      /* CCM through falling setpoints (battery load 2026-11-14; PD from 2026-11-15, not yet run with a PD sink) */
#define CCM_FLOOR_CYCLES         3u
#define CCM_KIND_SWITCH_DEFAULT  1u      /* CCM -> CCM across the mode / kind change (battery load 2026-11-14; PD from 2026-11-15, not yet run with a PD sink) */
#if defined(BATTERY_LOAD) && (BATTERY_LOAD)
#define CCM_ILIM_SLEW_MA_MS_DEFAULT 50u  /* battery load: CCM entry slews the limit at 50 A/s (2026-11-13) */
#else
#define CCM_ILIM_SLEW_MA_MS_DEFAULT 0u   /* PD: a load step meets the full limit at once (kept off 2026-11-15) */
#endif
#define CCM_PEAK_MA_DEFAULT      0u      /* 0 = the PEAK_PROTECT backstop */
#define CCM_ILIM_SRC_DEFAULT     1u      /* ID_MON */
#define CCM_ENTRY_RAMP_DEFAULT   1u      /* CCM entry: the limit's reference from V_out (buck_ccm_limit_from) */
#define CCM_ILIM_FAST_DEFAULT    1u      /* the newest ADC2 scan (adc_monitor.h ADC_ID_LIMIT_SCANS) */
#define ID_GAIN_PERMILLE_DEFAULT 991
#define ID_OFFSET_MA_DEFAULT     4
/* IS_MON: regulator_is_gain_permille / _offset_ma.  Bench 2026-11-11 section
 * 1, buck DCM into 25.3 ohm at 5-20 V out from 24.4 V, 85-724 mA on Dan's
 * input ammeter: meter = 1.0098 x IS_MON + 3.1 mA (residuals within 0.5 mA;
 * 6.7 mA with the regulator idle).  The 2026-11-09 fit (855 / +10) used a
 * meter with a ground loop in parallel, which read 13-17 % low.           */
#define IS_GAIN_PERMILLE_DEFAULT 1010
#define IS_OFFSET_MA_DEFAULT     3
#define CCM_HANDOVER_DEFAULT     1u
#define CCM_HANDOVER_VFW_MV      800u    /* freewheel drop in the valley estimate */
#define CCM_EXIT_DCM_ADD_MV      { 5000, 7000, 9000, 12000, 15000, 17000, 20000 }
#define CCM_EXIT_DCM_ADD_MA      {  169,  158,  150,   107,    83,    71,    82 }
#define CCM_EXIT_DCM_LEARN_MV    500u    /* the entry's value holds while the setpoint is within this */
#define CCM_MODE_SETTLE          4u      /* PID cycles in DCM before a mode change after CCM */
#define CCM_DUTY_ENTER_PCT       100u    /* CCM only while V_ref <= this % of V_in x D_max */
/* Boost forced CCM (buck_ccm.h, plans/regulation-strategy.md 3.5): 200 kHz,
 * in boost and in buck-boost once V_ref is ENTER_PERMILLE over the lowest V_out
 * the boost law reaches (boost_ccm_v_min, about 1.01 V_in); out under
 * EXIT_PERMILLE.  U0 is the integrator's first value when no learned one
 * exists.  -440: the board settled u at -390 to -493 mV in boost CCM at 28 V
 * from 24.3 V into 25.3 ohm (bench 2026-11-03, sweep_*.jsonl), so it makes
 * about 0.44 V more than the law expects.  Until 2026-11-12 this was +100
 * (the loss model, plans/scripts/ccm_bb.py): harmless into 25.3 ohm, but
 * into a pack 0.54 V of error is 4 A over the entry current for about a
 * millisecond (host test test_boost_pack: 3.8 A peak at a 1 A limit, 0.13
 * ohm).  One voltage and one load measured: a run into the resistor at the
 * pack's voltage learns the value for that band before the pack is on. */
#define CCM_BOOST_ENABLE_DEFAULT 1u
#define CCM_BOOST_ENTER_PERMILLE 1030u
#define CCM_BOOST_EXIT_PERMILLE  1010u
#define CCM_BOOST_U0_MV          (-440)
/* Auto CCM (regulator_ccm_enable 1) for boost CCM over buck-boost DCM: enter
 * when the DCM loop's command (its output-current estimate) reaches ENTER_MA,
 * leave when CCM's ID_MON mean is under EXIT_MA.  Model crossover 0.35 A at
 * 28 V from 24.9 V (ccm_bb.py); ID_MON reads 0.7x in boost CCM (bench
 * 2026-11-03: 768 mA for 1103 mA), so EXIT_MA is about 0.3 A real. */
#define CCM_BOOST_ENTER_MA       400u
#define CCM_BOOST_EXIT_MA        200u

/* Band CCM (buck_ccm.h, band; 2026-11-03): buck-boost in CCM for V_out near
 * V_in, where boost CCM cannot go (its floor is 1.01 V_in) and DCM
 * buck-boost rippled 0.74-0.78 V p-p at 24 V from 24.9 V, 25.3 ohm.  Q2 on
 * for CCM_BAND_Q2_NS (runtime regulator_ccm_band_q2_ns) after Q1 turns off at
 * the period start; Q4 pulses from CCM_BAND_MIN_ON_NS.  640 ns + 2 x 20 ns
 * of 5 us reaches 0.90 V_in at the shortest pulse (host test test_band).
 * Entered in buck-boost under boost's entry, at CCM_BAND_ENTER_PERMILLE of
 * the band's floor or more; left under CCM_BAND_EXIT_PERMILLE. */
#define CCM_BAND_ENABLE_DEFAULT  1u
#define CCM_BAND_Q2_NS           900u    /* 640 until 2026-12-11: floor 0.90 V_in, no overlap with buck */
#define CCM_BAND_Q2_NS_MIN       300u
#define CCM_BAND_Q2_NS_MAX       1500u
#define CCM_BAND_MIN_ON_NS       150u
#define CCM_BAND_ENTER_PERMILLE  1015u
#define CCM_BAND_EXIT_PERMILLE   1003u
/* Integrator at a band entry with nothing learned: bench 2026-11-03, 24 V from
 * 24.3 V, 25.3 ohm, settled at -0.46 V (forced and auto). */
#define CCM_BAND_U0_PERMILLE     (-19)
/* Band CCM must enter at or under the buck edge's way down (BB_DOWN_PERMILLE) at 200 kHz:
 * floor x CCM_BAND_ENTER_PERMILLE, floor = (T - q2) / (T - CCM_BAND_MIN_ON_NS), T = 5000 ns. */
_Static_assert((5000u - CCM_BAND_Q2_NS) * CCM_BAND_ENTER_PERMILLE <= BB_DOWN_PERMILLE * (5000u - CCM_BAND_MIN_ON_NS),
               "band CCM enters over the buck edge: no CCM kind between them");
#define CCM_DUTY_CLAMP_CYCLES    20u     /* leave after this many PID cycles at the longest pulse */
#define CCM_OCP_CYCLES           20u     /* 1 ms */
/* SW_OCP at ID_MON's full scale (2026-11-12): with regulator_ccm_ilim_src 1 the level is never over
 * regulator_ccm_ocp_fs_ma = (ADC_ID_FULL_SCALE_MA - CCM_OCP_FS_SWING_MA) after regulator_id_gain_permille and
 * _offset_ma, so a current past what ID_MON can read still trips (its reading sits pinned over that level).  A level
 * at the last ADC count might not: the INA281 (U8) output swings to just under its supply, which is likely the 3.3 V
 * the ADC reads against (inference from the schematic's power symbols, not measured).  150 mA raw is 90 mV.
 * CCM_OCP_MA_FULL_SCALE in regulator_ccm_ocp_ma: the full-scale level alone. */
#define CCM_OCP_FS_SWING_MA      150u
#define CCM_OCP_MA_FULL_SCALE    0xFFFFu
_Static_assert(CCM_REFRESH_NS_MAX + 3u * CCM_DEADTIME_NS_MAX + CCM_PULSE_GUARD_NS + CCM_MIN_ON_NS +
               CCM_MIN_Q2_END_NS < 1000000000u / 400000u,
               "the longest refresh, its dead times and the shortest pulses must fit the 400 kHz period");
_Static_assert(CCM_MIN_Q2_END_NS > CCM_DEADTIME_NS_MAX, "Q2 must be on before Q3 turns off");
_Static_assert(CCM_EXIT_PCT < CCM_ENTER_PCT, "CCM entry/exit need hysteresis");

/**
 * POWER_FILTER_SHIFT — Low-pass on the power and current telemetry
 * (regulator_p_in_mw, regulator_p_out_mw, regulator_i_out_filt_ma,
 * regulator_il_avg_ma): filtered += (sample - filtered) >> shift per PID
 * cycle; 5 is 1.6 ms.  Each sample is already a mean over the switching
 * period (adc_monitor.c, since 2026-10-21).
 */
#define POWER_FILTER_SHIFT 5u

/* =========================================================================
 * SECTION 7: SLOPE COMPENSATION TIMER (TIM6) CONSTANTS
 * =========================================================================*/

/**
 * SLOPE_COMP_ENABLED — Run the TIM6 staircase ramp (§7.5 option 1).
 *
 * SHELVED (2026-09-27, bench bring-up): the 2 MHz TIM6 ISR at NVIC priority 0
 * leaves ~85 CPU cycles per interrupt at 170 MHz, and ISR entry/exit plus
 * the body consume essentially all of them.  Once regulator_start() started
 * TIM6 the CPU never returned to thread level: regulator_start() did not
 * complete (outputs enabled, state stuck at IDLE, TIM7 PID never started)
 * and FreeRTOS tasks stopped running.  The §7.5 estimate of 12–36 % CPU did
 * not hold.
 *
 * With 0: TIM6 is never started; DAC3 CH1 holds the PID peak for the whole
 * period (reloaded each period by the HRTIM Timer A ISR), i.e. plain peak
 * current mode with NO slope compensation.  Subharmonic oscillation is
 * expected above ~50 % duty (§7.1) — keep duty < 50 % until a CPU-free ramp
 * (DAC3 hardware sawtooth reset by the HRTIM period, §7.5 option 3) or a
 * DMA-driven ramp (option 2) replaces this.
 */
#define SLOPE_COMP_ENABLED 0u

/**
 * TIM6_RATE_HZ — Slope compensation timer interrupt rate.
 * Units  : Hz
 * Value  : 2 MHz (10 ticks per switching period at 200 kHz; 4 at 500 kHz)
 * Purpose: Drives DAC3 CH1 staircase ramp.  Rate >> f_sw ensures smooth
 *          ramp approximation (§7.5 CPU budget: ~10–30 cycles/ISR).
 */
#define TIM6_RATE_HZ 2000000u

/**
 * TIM6_PRESCALER — TIM6 prescaler register value (PSC).
 * Units  : register value (0 = ÷1)
 * Derive : APBCLK / (PSC+1) / (ARR+1) = TIM6 rate.  PSC=0 → no division.
 *          (§7.3)
 */
#define TIM6_PRESCALER 0u

/**
 * TIM6_PERIOD_COUNTS — TIM6 auto-reload register value (ARR).
 * Units  : timer counts
 * Derive : ARR = SYSCLK_HZ / TIM6_RATE_HZ − 1 = 170e6 / 2e6 − 1 = 84. (§7.3)
 *          Period = (PSC+1)(ARR+1)/SYSCLK_HZ = 1×85/170e6 = 500 ns = 2 MHz ✓
 */
#define TIM6_PERIOD_COUNTS ((SYSCLK_HZ / TIM6_RATE_HZ) - 1u)

/* =========================================================================
 * SECTION 8: PID TIMER (TIM7) CONSTANTS
 * =========================================================================*/

/**
 * PID_EXECUTION_RATE_HZ — Default PID outer-loop execution rate.
 * Units  : Hz
 * Range  : [1000, 500000]
 * Value  : 20 kHz (every 10th switching period at 200 kHz). (§8.2)
 */
#define PID_EXECUTION_RATE_HZ 20000u

/**
 * LOOP_CROSSOVER_HZ / LOOP_C_INT_UF / LOOP_C_EXT_UF — Voltage loop
 * (2026-10-12).  The PID commands the average current into the output node,
 * I_cmd [mA]; the per-mode modulator (PID ISR step 6) turns it into a DCM
 * peak current and on-time.  The plant is then C dV/dt = I_cmd - I_load in
 * every mode, so the gains follow from the capacitance alone:
 *   kp = 2 pi fc C        [mA per mV]
 *   ki = kp 2 pi fc / 4   [mA per mV per s]  (PI zero two octaves below fc)
 * with C = LOOP_C_INT_UF, plus LOOP_C_EXT_UF once the output switch is on.
 * Values: fc 100 Hz (2026-10-12: at 300 Hz, 20 V and no load limit-cycled at
 *         3.9 kHz, 318 mV p-p: the loop sees only about 23 uF there, so the
 *         VBUS-side capacitance is not in the loop at that frequency, and the
 *         loop delay is about 63 us; at 100 Hz the low-frequency ripple fell
 *         to 200 mV p-p, 20 mV rms).  C_int 50 uF: chosen when the output side
 *         was taken to have an 82 uF electrolytic and 10 uF ceramics (KiCad
 *         dc-dc sheet), and the bench estimates were 19 uF (no-pulse decay,
 *         run 26) and 54 uF (L1/C resonance, run 5); the phase margin stays
 *         above 50 degrees from 19 to 100 uF with about 100 us of loop delay.
 *         The electrolytics (C14, C15) are not fitted (Dan, 2026-10-17): the
 *         output is 5 x 10 uF 50 V X7R 1206 (CL31B106KBHNNNE), which DC bias
 *         takes to about 16 uF at 20 V, 10 uF at 28 V, 7.5 uF at 36 V and
 *         6 uF at 48 V (Samsung bias curve).  The bench side adds the QT Py's
 *         100-120 uF input once the output switch closes.  plans/240w-roadmap.md
 *         section 2 weighs that against the 36 V oscillation.  The value is
 *         unchanged here.
 *         C_ext 250 uF: the bench VBUS side is under 300 uF (Dan, 2026-10-11).
 * All three are runtime-tunable (regulator_loop_fc_hz, regulator_c_int_uf,
 * regulator_c_ext_uf).  Measure C on the bench: during an up-ramp the
 * command settles at C * 80 V/s plus the load current.
 */
#define LOOP_CROSSOVER_HZ 100.0f
#define LOOP_C_INT_UF      50.0f
#define LOOP_C_EXT_UF     250.0f

/**
 * PEAK_PROTECT_PCT — The peak-current comparator (COMP1 -> EEV4) is a
 * protection backstop, not the modulator: the on-time ends every pulse (PID
 * ISR step 6).  Its threshold sits this far above the mode's peak limit
 * (DCM_MAX_PEAK_MA, DCM_MAX_PEAK_MA_BB, DCM_MAX_PEAK_MA_BOOST).  Units: percent.
 */
#define PEAK_PROTECT_PCT 150u
/** PEAK_PROTECT_MAX_MA — Ceiling on the comparator threshold: IL_MON reads to
 *  13.2 A (ADC_IL_FULL_SCALE_MA), so the threshold stays under it.        */
#define PEAK_PROTECT_MAX_MA 12500u

_Static_assert(PID_EXECUTION_RATE_HZ >= 1000u &&
                   PID_EXECUTION_RATE_HZ <= 500000u,
               "PID_EXECUTION_RATE_HZ out of valid range [1000, 500000]");

/**
 * TIM7_PRESCALER — TIM7 prescaler register value (PSC).
 * Units  : register value (0 = ÷1)
 */
#define TIM7_PRESCALER 0u

/**
 * TIM7_PERIOD_COUNTS — TIM7 auto-reload register value (ARR).
 * Units  : timer counts
 * Derive : ARR = SYSCLK_HZ / PID_EXECUTION_RATE_HZ − 1
 *          = 170e6 / 20e3 − 1 = 8499. (§8.2)
 *          Period = (0+1)(8499+1)/SYSCLK_HZ = 8500/170e6 = 50 µs = 20 kHz ✓
 */
#define TIM7_PERIOD_COUNTS ((SYSCLK_HZ / PID_EXECUTION_RATE_HZ) - 1u)

/* =========================================================================
 * SECTION 9: NVIC PRIORITY ASSIGNMENTS
 * =========================================================================*/

/**
 * NVIC priority assignments (§13.2).
 * FreeRTOS configLIBRARY_MAX_SYSCALL_INTERRUPT_PRIORITY = 5 (confirmed IOC).
 * Regulator ISRs must be numerically less than 5 (higher urgency).
 * FreeRTOS API calls are prohibited from these ISRs.
 */

/** TIM6 (slope compensation) — most latency-sensitive; fires every 500 ns. */
#define NVIC_PRIORITY_SLOPE_COMP_TIM6 0u

/** HRTIM period + fault — must reload DAC before blanking window expires. */
#define NVIC_PRIORITY_HRTIM 1u

/** TIM7 (PID) and ADC completion — paired; must be below HRTIM. */
#define NVIC_PRIORITY_PID_TIM7 2u

/** TIM4 — the SWITCH_PULSE reconnect (bench, regulator.h), 1 us one-pulse.
 *  Above the PID ISR so the open time does not wait for a PID cycle. */
#define NVIC_PRIORITY_SWITCH_PULSE_TIM4 1u

/** UCPD1 / PD stack — FreeRTOS-managed (confirmed IOC: priority 5). */
#define NVIC_PRIORITY_UCPD1 5u

/* =========================================================================
 * SECTION 10: PID CONTROLLER PARAMETERS
 * =========================================================================*/

/**
 * PID_OUTPUT_MIN — Minimum PID output (DAC counts).
 * Units  : DAC counts (0–4095)
 * Value  : 0  (zero current threshold → regulator effectively idle)
 */
#define PID_OUTPUT_MIN 0

/**
 * PEAK_TRIP_DELAY_NS — Delay from the inductor current reaching the DAC
 * threshold to the high-side gate actually turning off (added 2026-09-27).
 * Units  : ns
 * Purpose: INA281 (1.3 MHz), COMP1, HRTIM and the gate driver act this long
 *          after the threshold is crossed, and the current keeps rising at
 *          (V_in − V_out)/L meanwhile, so the real peak is the threshold plus
 *          di/dt × t_d: about 0.8 A at 24 V in, 5 V out, 4.7 µH.  regulator.c
 *          lowers the DAC by that amount so the PID output is the peak that
 *          actually happens.  Bench estimate from run 2 (V_out rose 1.0 V and
 *          1.5 V per PID period on commands that allowed no net current);
 *          measure it with a probe on IL_MON and the switch node, and set it.
 */
#define PEAK_TRIP_DELAY_NS 200u

/**
 * PID_OUTPUT_MAX — Maximum PID output (DAC counts).
 * Units  : DAC counts (0–4095)
 * Derive : 4000 counts × 3.3 V / 4096 / 0.250 V·A⁻¹ ≈ 12.9 A peak
 *          inductor current.  Rationale: (§8.6)
 *            - DAC ceiling: 4095 → 13.2 A; PID_OUTPUT_MAX = 4000 leaves
 *              small margin below the DAC rail.
 *            - Inductor I_sat = 21 A (IHLP6767GZER4R7M11) → 4000 counts
 *              is 61 % of I_sat → adequate margin.
 *            - FET peak: EPC2306 = 200 A, EPC2302 = 400 A (Dan v0.1.2j)
 *              → FET peak far exceeds this ceiling; inductor saturation
 *              is the operative hardware constraint.
 * NOTE   : Peak *inductor* current ≠ output current.  In boost mode
 *          I_L_avg = I_out / (1−D); a 5 A output at D=0.75 requires
 *          I_L ≈ 20 A.  A 5 A inductor limit would prevent boost-mode
 *          operation entirely.
 */
#define PID_OUTPUT_MAX 4000

_Static_assert(PID_OUTPUT_MAX > PID_OUTPUT_MIN && PID_OUTPUT_MAX <= 4095,
               "PID_OUTPUT_MAX must be in (PID_OUTPUT_MIN, 4095]");

/* =========================================================================
 * SECTION 11: VOLTAGE SETPOINT LIMITS
 * =========================================================================*/

/**
 * SETPOINT_MIN_MV — Minimum valid voltage setpoint.
 * Units  : millivolts
 * Value  : 5000 mV (USB PD SPR minimum, 5 V). (§9.2)
 */
#define SETPOINT_MIN_MV 5000u

/**
 * SETPOINT_MAX_MV — Maximum valid voltage setpoint.
 * Units  : millivolts
 * Value  : 48000 mV (USB PD EPR maximum, 48 V). (§9.2)
 */
#define SETPOINT_MAX_MV 48000u

/* =========================================================================
 * SECTION 12: SOFTWARE SAFETY THRESHOLDS
 * =========================================================================*/

/**
 * OVP_ABSOLUTE_MV — Absolute output overvoltage protection threshold.
 * Units  : millivolts
 * Derive : 110 % × 48 V EPR maximum = 52.8 V. (§10.2)
 *          Hardware ceiling is ADM1270 OVP at 60 V.
 * NOTE   : This is a compile-time constant — NOT runtime-tunable.
 *          It represents a hard safety limit below the hardware OVP.
 */
#define OVP_ABSOLUTE_MV 52800u

/**
 * OVP_RELATIVE_PCT — Relative output overvoltage threshold (% of setpoint).
 * Units  : percent
 * Value  : 110  (10 % overshoot above setpoint triggers fault). (§10.2)
 * Range  : [105, 150]
 */
#define OVP_RELATIVE_PCT 110u
#define OVP_RELATIVE_CYCLES 3u   /* PID cycles (150 us) over OVP_RELATIVE_PCT before SW_OVP */

/**
 * OVP_HOLD_RELEASE_PCT — A downward transition holds the relative OVP at the
 * level it started from (SETPOINT_SLEW_DOWN_MV_PER_CYCLE); the hold ends once
 * the setpoint has reached the target and V_out is within this much above it.
 * Units  : percent of the setpoint
 */
#define OVP_HOLD_RELEASE_PCT 5u
_Static_assert(OVP_HOLD_RELEASE_PCT < OVP_RELATIVE_PCT - 100u,
               "the OVP hold must release inside the relative OVP window");
_Static_assert(PULSE_SKIP_ABOVE_MV * 100u < SETPOINT_MIN_MV * (OVP_RELATIVE_PCT - 100u),
               "pulse skipping must engage below the relative OVP");

/**
 * UVP_RELATIVE_PCT — Relative output undervoltage threshold (% of setpoint).
 * Units  : percent
 * Value  : 50  (50 % below setpoint indicates loss of regulation). (§10.2)
 * Range  : [20, 90]
 */
#define UVP_RELATIVE_PCT 50u

/**
 * VIN_START_MIN_MV — Least V_in (VS_MON, input path on) regulator_start()
 * accepts; below it the start is refused and the regulator stays IDLE.
 * Units  : millivolts
 * Value  : 9000, the brown-out level in plans/regulation-strategy.md 3.7.
 *          The stage has only run from the 24 V supply.
 * Purpose: 2026-11-09, the G474 booted before the bench supply and a start
 *          at V_in 33 mV latched SW_UVP, which only clear-fault released.
 */
#define VIN_START_MIN_MV 9000u

/* =========================================================================
 * Battery-load build (BATTERY_LOAD, cmake --preset Battery, plans/lipo-load.md)
 *
 * A LiPo (3S to 8S) on VBUS behind a series resistor and a fuse, as a power
 * sink.  The pack is never charged full (managed by the operator), so there
 * is no charge termination.  OUTPUT_DIS (the VBUS discharge, after the output
 * switch) would short the pack and is never asserted.  START measures the
 * pack, starts at its voltage with the switch open, closes the switch once
 * V_out is there, then ramps to the ceiling with regulator_ccm_ilim_ma as
 * the current: the shared limiter (step 5d) holds V_out at V_pack + I R.
 * =========================================================================*/

/**
 * BATTERY_CEILING_MAX_MV — Highest ceiling (START / SET_VOLTAGE) accepted.
 * 34000: over an 8S pack's 33.6 V full, so a pack read plus the run's margin
 * still starts near full (it was 25000, for 6S, until 2026-11-12).  The
 * operator picks the ceiling per pack; this only stops a typo.  The output
 * ceramics are 50 V parts and SW_OVP trips at OVP_RELATIVE_PCT of the target.
 */
#define BATTERY_CEILING_MAX_MV   34000u
_Static_assert(BATTERY_CEILING_MAX_MV * OVP_RELATIVE_PCT / 100u < 40000u,
               "battery ceiling: the relative OVP above it must stay under 40 V on the 50 V output ceramics");

/**
 * BATTERY_MEASURE_MS — Output switch closed with every FET off before the
 * pack is read on VD_MON: the pack charges the converter-side ceramics
 * through the series resistor and Q5/Q6 (their gate turns on in about a
 * millisecond, bench/README.md).
 */
#define BATTERY_MEASURE_MS       30u

/**
 * BATTERY_KEEPALIVE_MS — RUNNING stops (switch open) when
 * regulator_battery_keepalive has not changed for this long.  `bu battery
 * run` writes it every ~0.2 s.  There is no PD stack to time a contract out.
 */
#define BATTERY_KEEPALIVE_MS     2000u

/**
 * BATTERY_VIN_RISE_MV / BATTERY_VIN_RISE_CYCLES — SW_VIN_RISE fault when V_in
 * sits this far above its value at the start for this many PID cycles:
 * power going back into the input, which the bench supply cannot sink.
 */
#define BATTERY_VIN_RISE_MV      2000u
#define BATTERY_VIN_RISE_CYCLES  3u

/**
 * BATTERY_CL_UVP_MV — UVP floor while limiting (regulator_cl_uvp_mv): with a
 * pack V_out cannot fold far, but a resistor-only run folds to I R.
 */
#define BATTERY_CL_UVP_MV        3000u

/**
 * MODE_HYSTERESIS_MV — Hysteresis band around V_in ≈ V_out for mode selection.
 * Units  : millivolts
 * Value  : 1000 mV (1.0 V). (§5.1, Round 3 Q8)
 * Purpose: Prevents mode chattering when V_in ≈ V_setpoint.
 * Adjust : Empirically if chattering occurs near the buck/boost boundary.
 */
#define MODE_HYSTERESIS_MV 1000u

/**
 * BUCK_VIN_MARGIN_MV — Additional V_in margin required above V_out in buck
 * mode. Units  : millivolts Value  : 500 mV (0.5 V guard band). Purpose:
 * Ensures the converter can maintain regulation in buck mode (§10.2).
 *          V_in_min(buck) = V_out_target + MODE_HYSTERESIS_MV (used for mode
 *          selection); BUCK_VIN_MARGIN_MV is the fault-trigger margin.
 * TODO(hardware): Verify this margin is sufficient at the actual operating
 *                 point during bring-up.
 */
#define BUCK_VIN_MARGIN_MV 500u

/**
 * BOOST_VIN_MARGIN_MV — Additional V_out margin required above V_in in boost
 * mode. Units  : millivolts Value  : 500 mV (0.5 V guard band). Purpose:
 * Ensures the converter can maintain regulation in boost mode (§10.2).
 * TODO(hardware): Verify during bring-up.
 */
#define BOOST_VIN_MARGIN_MV 500u

/**
 * BOOST_PRECHARGE_BELOW_VIN_MV — How far under V_in the buck leg precharges
 * the output before a boost start hands over to boost (regulator.c,
 * boost_precharge).
 * Units  : millivolts
 * Value  : 2000 mV (2026-09-28, after runs 32 and 33 rang to 36 to 38 V at a
 *          28 V target from an empty output)
 * Purpose: Q1 turning fully on steps V_in minus V_out across L1 and C_out;
 *          the undamped ring reaches up to twice that step above V_out and
 *          Q3's reverse conduction holds the peak.  2 V under 24 V in is at
 *          most about 26 V, under a 28 V target.
 */
#define BOOST_PRECHARGE_BELOW_VIN_MV 2000u

/**
 * BOOST_PRECHARGE_DONE_MARGIN_MV — How close V_out must be to the precharge
 * cap before the hand-over to boost.
 * Units  : millivolts
 * Value  : 500 mV
 */
#define BOOST_PRECHARGE_DONE_MARGIN_MV 500u

/**
 * MAX_CONSECUTIVE_BACKSTOPS_DEFAULT — Default consecutive-backstop fault
 * threshold. Units  : count Value  : 3 (runtime-mutable, see §10.4) Range  :
 * [1, 10]
 */
#define MAX_CONSECUTIVE_BACKSTOPS_DEFAULT 3u

/* =========================================================================
 * SECTION 13: SOFT-START PARAMETER
 * =========================================================================*/

/**
 * SOFT_START_RAMP_MS — Soft-start ramp duration.
 * Units  : milliseconds
 * Value  : 5 ms (advisory, not safety-critical; see §11.2)
 * Derive : Sets setpoint ramp from 0 to V_target over this interval.
 *          At 20 kHz PID rate = 100 ramp steps.
 */
#define SOFT_START_RAMP_MS 5u

/**
 * SOFT_START_SETTLE_MS / SOFT_START_SETTLE_PCT — After the ramp, the relative
 * UVP stays off until V_out first reaches SOFT_START_SETTLE_PCT of the
 * setpoint, for at most SOFT_START_SETTLE_MS; then it arms either way, so a
 * shorted output still faults (20 ms + the 5 ms ramp, well inside the PD
 * source's 275 ms tSrcTurnOn).
 * Why    : 2026-12-13, 11.8 V in: the 5 V start's V_out was 2.47 V at the
 *          ramp's end, rising ~1.25 V/ms (regulator_fault_trace), and every
 *          attach latched SW_UVP (43 of 43).  The loop lags the ramp; it is
 *          not oscillating.  regulator_start_settle_ticks reports the lag.
 */
#define SOFT_START_SETTLE_MS  20u
#define SOFT_START_SETTLE_PCT 90u

/* =========================================================================
 * SECTION 14: ADC SCALING CONSTANTS
 * =========================================================================*/

/**
 * ADC_FULL_SCALE_COUNTS — 12-bit ADC full-scale value.
 * Units  : ADC counts
 * Value  : 4096 (2^12)
 */
#define ADC_FULL_SCALE_COUNTS 4096u

/**
 * VREF_MV — ADC voltage reference.
 * Units  : millivolts
 * Value  : 3300 mV (V_DDA = 3.3 V)
 */
#define VREF_MV 3300u

/**
 * VD_MON_FULL_SCALE_MV / VS_MON_FULL_SCALE_MV — Full-scale physical voltage
 * for the two voltage channels, one constant each, calibrated on the bench.
 * Units  : millivolts
 * Derive : Nominal, from the divider: R_low / (R_high + R_low)
 *          = 5820 / (100000 + 5820) = 0.05500; 3.3 V / 0.05500 = 60.0 V, so
 *          V_mV = raw × 60000 / 4096 ≈ 14.65 mV/count (§3.4, Appendix D).
 *          Measured 2026-09-28 07:2x against the DS1104Z (10x probes) with
 *          the regulator running buck at maximum pulse into 33 ohm: VD_MON
 *          averaged 3794 mV over 512 PID samples while CH4 on TP2 averaged
 *          4.955 V (ratio 1.306; the same ratio, 1.27 to 1.31, at 5.0 V in
 *          run 14 and at 7.2 V idle), and VS_MON averaged 25278 mV while CH1
 *          on TP1 averaged 23.95 V (ratio 0.947).  Dan, 2026-09-28 07:36:
 *          the oscilloscope is right, the ADC needs calibration.  Gain only;
 *          no offset was resolvable from those points.  The cause of the
 *          30 percent VD_MON error is not known.
 */
/* 2026-09-28 evening: 80600 (x1.028) for the HRTIM-triggered, 8x oversampled
 * VD_MON (6.5-cycle samples, 1.6 M conversions/s): the scope on TP2 read
 * 1.7, 2.7 and 3.0 percent above the ADC at 12, 20 and 28 V.  The likely
 * cause is the sample capacitor's charge draw through the ~5.5 kOhm divider
 * at that rate (about 10 uA), a gain error that did not show at 12.5 kHz.
 * Recalibrate if the ADC1 sampling time, ratio or trigger rate changes. */
/* 2026-10-10: recalibrated against a meter after the X-NUCLEO-SRC1M1 came
 * off the G474, which changed the loading on PA0 and PA4 (Arduino A0, A2).
 * At a 15 V PD contract with no load, VBUS at TP2 read 13.32 V on the meter
 * while VD_MON averaged 15002 mV over 12 reads, and the supply read 24.56 V
 * while VS_MON averaged 20071 mV.  Both channels now sit near 1.16 x
 * nominal, VD_MON about 3 percent more (the sampling draw above).
 * Recalibrate whenever the wiring on PA0 or PA4 changes. */
/* 2026-10-12: D3 (the clamp on VD_MON) leaked ahead of its knee: the ADC
 * read 0.2, 0.9, 2.9 and 15.3 percent low at 20, 24, 28 and 36 V (meter at
 * TP2: 20.03, 24.22, 28.84, 42.5 V), so a 36 V contract put 42.5 V on VBUS.
 * With D3 disconnected the meter read 19.87, 23.80, 27.70 and 35.05 V with
 * the ADC at 20.02, 24.05, 28.00 and about 35.65 V (36 V hunting): a gain
 * error only, fitted by least squares, residuals -106 to +144 mV.  D2 on
 * VS_MON is still fitted (0.9 percent low at 24 V). */
/* 2026-11-11 (bench section 6), battery-load build, against the scope's trace
 * medians (CH2 on V_in, CH4 on V_out, 18 load points, 0.1 to 4.5 A):
 *   VS_MON read 0.54 percent low at 24.4 to 24.6 V (ratio 0.99462, standard
 *   deviation 0.0007, the same in DCM and CCM): 69500 -> 69876.
 *   VD_MON read high at 15.1 to 15.4 V by an amount that depends on the
 *   operating point: +0.32 V at the pack read (every FET off), +0.23 to
 *   +0.45 V in DCM, +0.27 to +0.69 V in CCM.  Not one gain, so not changed. */
#define VD_MON_FULL_SCALE_MV 70645u   /* 71560 x 0.98721 */
#define VS_MON_FULL_SCALE_MV 69876u   /* 69500 / 0.99462 (2026-11-11); 69500 = 56800 x 24.56 / 20.071 */

/**
 * ADC_IL_FULL_SCALE_MA — Full-scale physical current for IL_MON / IS_MON.
 * Units  : milliamps
 * Derive : Sensitivity = R_shunt × Gain = 5 mΩ × 50 = 250 mV/A.
 *          ADC full-scale = 3.3 V → full-scale current = 3.3 / 0.250 = 13.2 A.
 *          Scaling: I_mA = ADC_raw × 13200 / 4096 ≈ 3.22 mA/count.
 *          (§3.3, §6.2, Appendix D)
 */
#define ADC_IL_FULL_SCALE_MA 13200u

/**
 * ADC_ID_FULL_SCALE_MA — Full-scale physical current for ID_MON.
 * Units  : milliamps
 * Derive : Sensitivity = 12 mΩ × 50 = 600 mV/A.
 *          Full-scale = 3.3 / 0.600 = 5.5 A.
 *          Scaling: I_mA = ADC_raw × 5500 / 4096 ≈ 1.34 mA/count.
 *          (§3.3, Appendix D)
 */
#define ADC_ID_FULL_SCALE_MA 5500u

/* =========================================================================
 * SECTION 15: DAC3 SCALING CONSTANTS (Slope Compensation / Current Setpoint)
 * =========================================================================*/

/**
 * DAC_FULL_SCALE_COUNTS — 12-bit DAC full-scale value.
 * Units  : DAC counts
 * Value  : 4096 (2^12); maximum usable count = 4095.
 */
#define DAC_FULL_SCALE_COUNTS 4096u

/**
 * IL_MON_GAIN_VV, IL_MON_ZERO_MV — the IL_MON amplifier (U7) as COMP1 sees it.
 *
 * 2026-11-22: U7 (INA281A2, 50 V/V, 0 V at 0 A) replaced by an AD8410A on an
 * adapter board (KiCad/ad8410a_adapter).  REF1 and REF2 are tied together
 * on the adapter and that node is left floating (Dan, 2026-12-17; an earlier
 * note here said REF1 to VS and REF2 to GND, which was wrong), so the 0 A
 * level is whatever the internal REF network settles to, not a set value.
 *   IL_MON_GAIN_VV : 20 V/V is the AD8410A's fixed gain as remembered, NOT
 *                    yet checked against the datasheet or measured.
 *   IL_MON_ZERO_MV : IL_MON at 0 A.  1636 mV measured 2026-11-22 at idle
 *                    (scope VAVG, 0.5 V/div, 20 MHz BWL, so about +-20 mV),
 *                    with the board's 3V3 fed from the Nucleo.  (Earlier the
 *                    board's 3V3 rail was down and IL_MON idled at 0.53 V.)
 * Old part: -DIL_MON_GAIN_VV=50 -DIL_MON_ZERO_MV=0 (DAC_COUNTS_PER_AMP 310).
 * 2026-12-09: INA293A1 (20 V/V, 0 V at 0 A, one direction only): the
 * defaults, IL_SENSE_DIFF 0, gain 20, zero 0 (DAC_COUNTS_PER_AMP 124).
 *
 * 2026-12-08: test part MCP6C02T-020 in the AD8410A's place (IL_SENSE_DIFF).
 * Its 0 A output is its REF pin, which the MCU drives (il_sense.c): DAC3 CH2
 * -> OPAMP3 (PB1 out, PB2 feedback from the REF node after an isolation
 * resistor) -> REF.  IL_MON_ZERO_MV is then IL_REF_MV.
 * AD8410A again: -DIL_SENSE_DIFF=0.
 * From DS20006129B (rev B, 2018-2019, a third-party mirror copy): G_DM 20 V/V
 * for -020 (Table 1-2); REF range 0 to VDD - 1.25 V; REF needs a low-impedance
 * source (RWR <= 1 ohm, op-amp buffer >= 1 MHz, 5.1.6): OPAMP3's GBW is
 * 13 MHz typ.  Not checked on the bench:
 *   - VIP (R5's common mode is SW2) must stay at 3.0-65 V (HV POR off below
 *     1.7-1.95 V) and slew under +-25 V/us.  SW2 goes to 0 V at each output
 *     bootstrap refresh and in boost, with fast GaN edges.
 *   - BW 500 kHz, chopping at 25 kHz: slow against a 200 kHz ramp.
 * G474 OPAMP: CLOAD <= 50 pF, ILOAD <= 500 uA (DS12288 Table 80), so no
 * large bypass capacitor directly on PB1.
 */
/** IL_SENSE_DIFF — 1: MCP6C02T-020 with MCU-driven REF and a differential
 *  ADC1 conversion of IL_MON against that REF (il_sense.h).  0: single-ended
 *  IL_MON (COMP1 only), the INA293A1 since 2026-12-09.  The MCP6C02 was not
 *  viable on R5 (bench/results/2026-12-08/il-mcp6c02). */
#ifndef IL_SENSE_DIFF
#define IL_SENSE_DIFF 0u
#endif
/** IL_REF_MV — the REF level (0 A output).  Mid-supply: the G4's differential
 *  ADC wants both inputs near VREF+/2 (RM0440 21.4.7), and it leaves equal
 *  swing for current in both directions. */
#ifndef IL_REF_MV
#define IL_REF_MV 1650u
#endif
/** IL_AMP_VDD_MV — the MCP6C02T's VDD (assumed the 3V3 rail).  Its REF range
 *  ends at VDD - 1.25 V (DS20006129B Table 1-2, VRH): 2050 mV at 3.3 V. */
#ifndef IL_AMP_VDD_MV
#define IL_AMP_VDD_MV 3300u
#endif
#define IL_REF_MAX_MV (IL_AMP_VDD_MV - 1250u)
#if IL_SENSE_DIFF && (IL_REF_MV > IL_REF_MAX_MV)
#error "IL_REF_MV is above the MCP6C02's REF range (VDD - 1.25 V)"
#endif
#ifndef IL_MON_GAIN_VV
#define IL_MON_GAIN_VV 20u
#endif
/** IL_ZERO_TRIM_MV — the MCP6C02's 0 A output against REF [mV, signed]
 *  (IL_SENSE_DIFF).  Bench 2026-12-08, SW2 biased to 4.8 V, no switching: the
 *  differential ADC read 2038 against 2048 (-10 counts, 1.611 mV each), i.e.
 *  -16 mV / -160 mA, steady to +-6 mA over three reads.  Applied to the ADC's
 *  zero (il_sense_zero_counts) and to COMP1's (IL_MON_ZERO_MV); the split
 *  between the amp's offset, OPAMP3's and the ADC's own differential offset
 *  was not measured, so the two can differ by the ADC's share. */
#ifndef IL_ZERO_TRIM_MV
#define IL_ZERO_TRIM_MV (-16)
#endif
/** IL_REF_DRIVE — 1: the amp's REF node is driven from PB1 by OPAMP3 as an
 *  internal follower of DAC3 CH2 (il_sense.c), single-ended IL_MON as before.
 *  2026-12-17: AD8410A back on R5, its REF1/REF2 tied together and wired to
 *  PB1 (the node floats otherwise).  REF to output is 1 V/V with the pins in
 *  parallel; the load is 2 x 60 kohm in parallel (AD8410A Rev D, Theory of
 *  Operation), ~55 uA at 1.65 V. */
#ifndef IL_REF_DRIVE
#define IL_REF_DRIVE 0u
#endif
#if IL_REF_DRIVE && IL_SENSE_DIFF
#error "IL_REF_DRIVE is the single-ended AD8410A setup; IL_SENSE_DIFF drives REF itself"
#endif
#ifndef IL_MON_ZERO_MV
#if IL_SENSE_DIFF
#define IL_MON_ZERO_MV ((uint32_t)((int32_t)IL_REF_MV + (IL_ZERO_TRIM_MV)))
#elif IL_REF_DRIVE
#define IL_MON_ZERO_MV IL_REF_MV
#else
/* INA293A1 (20 V/V, unidirectional, 0 V at 0 A); 1636 for the AD8410A. */
#define IL_MON_ZERO_MV 0u
#endif
#endif

/** IL_MON_ZERO_DAC_COUNTS — DAC3 code at IL_MON's 0 A level (3.3 V ref). */
#define IL_MON_ZERO_DAC_COUNTS ((IL_MON_ZERO_MV * DAC_FULL_SCALE_COUNTS + 1650u) / 3300u)

/** IL_ZERO_SEARCH_COUNTS — il_zero_measure's window either side of
 *  IL_MON_ZERO_DAC_COUNTS (+-1.6 A at 124 counts/A).  With the MCP6C02
 *  (IL_SENSE_DIFF) +-40 (+-0.32 A): at a start SW2, the amp's VIP, is under its
 *  3 V minimum (HV POR below 1.7-1.95 V) and IL_MON sits 0.2-0.4 V under REF
 *  (bench 2026-12-08), so a wide search would latch that as the zero; the
 *  narrow one fails and IL_MON_ZERO_DAC_COUNTS (with IL_ZERO_TRIM_MV) stands. */
#if IL_SENSE_DIFF
#define IL_ZERO_SEARCH_COUNTS 40u
#else
#define IL_ZERO_SEARCH_COUNTS 200u
#endif

/**
 * DAC_COUNTS_PER_AMP — DAC counts per ampere of peak inductor current.
 * Units  : counts / A
 * Derive : R5 × gain / (V_REF / DAC_counts)
 *          INA281A2: 5 mΩ × 50 = 250 mV/A → 310 counts/A
 *          AD8410A : 5 mΩ × 20 = 100 mV/A → 124 counts/A
 * NOTE   : Direction is: more DAC counts → higher comparator threshold →
 *          higher peak current before COMP1 trips.  A current maps to
 *          IL_MON_ZERO_DAC_COUNTS + this slope (IL_MA_TO_DAC_COUNTS); a
 *          DAC code under the zero level trips COMP1 at any current (safe).
 */
#define DAC_COUNTS_PER_AMP \
    ((INDUCTOR_SHUNT_R5_MOHM * IL_MON_GAIN_VV * DAC_FULL_SCALE_COUNTS + 1650u) / 3300u)

/** IL_MA_TO_DAC_COUNTS — COMP1 threshold (DAC3 CH1 code) for a peak current. */
#define IL_MA_TO_DAC_COUNTS(ma) \
    (IL_MON_ZERO_DAC_COUNTS + ((uint32_t)(ma) * DAC_COUNTS_PER_AMP) / 1000u)

/**
 * SLOPE_STEP_NUMERATOR — Numerator for slope-step integer computation.
 * SLOPE_STEP_DENOMINATOR — Denominator for slope-step integer computation.
 *
 * Purpose: At each TIM6 tick, DAC3 CH1 decreases by step_counts, where:
 *   step_counts = V_out_V / L_H × DAC_COUNTS_PER_AMP / TIM6_RATE_HZ   (buck)
 *              = V_out_mV × DAC_COUNTS_PER_AMP / (L_uH × TIM6_RATE_HZ × 1000)
 *
 * For integer arithmetic:
 *   step_counts = V_out_mV × SLOPE_STEP_NUMERATOR / SLOPE_STEP_DENOMINATOR
 *
 * Derive: L = 4.7 µH = 4700 nH.
 *   step = V_out_mV × 310 / (4700 × 2000000 / 1000)
 *        = V_out_mV × 310 / 9400000
 *        = V_out_mV × 31 / 940000
 *
 * At V_out = 20 V = 20000 mV:  step = 20000 × 31 / 940000 = 0.66 → rounds to 1.
 * NOTE: This gives approximately 1 count/tick at 20 V. The spec says the
 * exact slope formula uses floating-point for pre-computation (§7.2); the
 * ISR itself only subtracts the precomputed integer step value.
 *
 * Cross-check at 20 V: step_float = (20/4.7e-6) × 310.2 / 2e6 = 0.660.
 * Integer approximation: 20000 × 31 / 940000 = 0.66 → truncates to 0!
 *
 * TODO: For a more accurate integer formula, scale the numerator/denominator.
 * Recommend: step_counts = (uint32_t)(V_out_mv * 33) / 1000000;
 * Cross-check: 20000 × 33 / 1000000 = 0.66 → still 0 with integer division.
 * The correct approach is floating-point pre-computation in pid_isr (§7.2):
 *   slope_comp_update_step() computes step_counts as a float, then stores
 *   the integer floor. Values < 1 should map to 1 to ensure the ramp moves.
 *
 * (§7.2, §7.3, Appendix E)
 */
#define INDUCTOR_VALUE_UH (INDUCTOR_VALUE_NH / 1000u) /* integer part; float in slope_comp.c */
#define INDUCTOR_VALUE_UH_TENTHS ((INDUCTOR_VALUE_NH % 1000u) / 100u) /* fractional tenth */

/* =========================================================================
 * SECTION 16: POWER STAGE HARDWARE PARAMETERS
 * =========================================================================*/

/**
 * These are reference constants for documentation/assertion purposes.
 * They are not used in computation directly but anchor the scaling constants
 * in §14–§15 to their physical basis.
 */

/** Inductor value in nanohenries.  4700: IHLP6767GZER4R7M11.  2026-12-17 Dan
 *  fitted a 1 uH, 58 A part (CMake INDUCTOR_NH=1000).  Every law that turns a
 *  current into a time reads this, so it must match the part on the board. */
#ifndef INDUCTOR_VALUE_NH
#define INDUCTOR_VALUE_NH 4700u
#endif

/** Inductor saturation current in milliamps (Vishay datasheet; Round 3 Q7). */
#define INDUCTOR_ISAT_MA 21000u

/** Input shunt R25 in milliohms (physical inspection, [Jonah]; §3.3). */
#define INPUT_SHUNT_R25_MOHM 5u

/** Inductor shunt R5 in milliohms (schematic; §3.3). */
#define INDUCTOR_SHUNT_R5_MOHM 5u

/** Output shunt R6 in milliohms (schematic; §3.3). */
#define OUTPUT_SHUNT_R6_MOHM 12u

/** Current-sense amplifier gain for all three shunts (INA281A2, INA293A2). */
#define CURRENT_SENSE_AMP_GAIN_VV 50u

#ifdef __cplusplus
}
#endif

#endif /* REGULATOR_CONFIG_H */
