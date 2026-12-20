/**
 * @file    pd_bench_config.h
 * @brief   USB-PD source policy for bench bring-up: which PDOs are offered,
 *          at what current, and whether EPR and VCONN are enabled.
 *
 * Every limit that decides what a connected sink (dummy load, EPR tester,
 * laptop) may draw lives here, so a review of this file is a review of
 * what the port can do.  With no bench options:
 *
 *   - 5 V and 9 V fixed PDOs at PD_SRC_MAX_CURRENT_MA (3 A).
 *   - EPR Mode Capable advertised (the linked USB-PD core, V5.4.1, defines
 *     USBPDCORE_EPR), but no EPR PDO: a sink can enter EPR mode and exchange
 *     EPR_Source_Capabilities, EPR_Request and EPR_KeepAlive while VBUS
 *     stays at SPR voltages.
 *   - VCONN off, so EPR entry ends in EPR_Mode (Enter Failed): the library
 *     needs VCONN to read the cable's e-marker.
 *
 * CMake bench options add, each checked below:
 *   PD_BENCH_15V, PD_BENCH_20V   15 V and 20 V fixed (3 A)
 *   PD_BENCH_24V                 a non-spec 24 V fixed PDO (buck-boost band)
 *   PD_BENCH_PPS                 one SPR PPS APDO (3 A)
 *   PD_VCONN                     the rig's two VCONN switches (section 3)
 *   PD_BENCH_EPR_28V             28 V / 5 A fixed EPR
 *   PD_BENCH_EPR_36V, _48V       36 V and 48 V / 3 A fixed EPR
 *   PD_BENCH_EPR_AVS             one EPR AVS APDO, 15-28 V, 140 W, 5 A
 * The EprPps preset (CMakePresets.json) turns on all of them but 24 V.
 *
 * Raising any limit is a bench decision; the _Static_asserts below hold
 * the ones the firmware can check.
 *
 * Bench load since 2026-12-07: the QT Py buck load (bench/buck-load-qtpy)
 * with a 1 ohm / 100 W ballast; since 2026-12-12 through the USB-C cable and
 * the SRC1M1 receptacle.  The 25 ohm / 25 W resistor that several values
 * below were first chosen for is off; where that still shows, it says so.
 */

#ifndef PD_BENCH_CONFIG_H
#define PD_BENCH_CONFIG_H

#include "regulator_config.h"

/* =========================================================================
 * SECTION 1: SPR fixed PDOs
 * =========================================================================*/

/**
 * PD_SRC_MAX_CURRENT_MA — Current offered in every PDO.
 * Units  : mA (PDO resolution 10 mA)
 * Value  : 3000 mA since 2026-10-15 (500 mA before): the SPR maximum
 *          without a 5 A e-marked cable.  A sink may draw up to the RDO
 *          operating current it requests, capped by this.  In a fixed
 *          contract the regulator's current limit is this PDO current
 *          (pd_vbus.c fixed_ilim, PD_FIXED_ILIM_MAX_MA).
 * Raise  : not above 3 A (the 5 A cable rule, _Static_assert below).
 */
#define PD_SRC_MAX_CURRENT_MA       3000u

/** PD_SRC_PDO_9V_ENABLE / _15V_ / _20V_ — offer that fixed SPR PDO (1/0). */
#define PD_SRC_PDO_9V_ENABLE        1u
#if defined(PD_BENCH_15V) && (PD_BENCH_15V)
/* CMake -DPD_BENCH_15V=ON: the buck load's gate drive needs 12-15 V on its
 * input.  Reached in steps; see the checks at the end of this file. */
#define PD_SRC_PDO_15V_ENABLE       1u
#else
#define PD_SRC_PDO_15V_ENABLE       0u
#endif
#if defined(PD_BENCH_20V) && (PD_BENCH_20V)
/* CMake -DPD_BENCH_20V=ON (needs PD_BENCH_15V): reached from 15 V. */
#define PD_SRC_PDO_20V_ENABLE       1u
#else
#define PD_SRC_PDO_20V_ENABLE       0u
#endif
#if defined(PD_BENCH_24V) && (PD_BENCH_24V)
/* CMake -DPD_BENCH_24V=ON: a 24 V fixed PDO after the others in the SPR list.
 * Bench only: the spec stops SPR fixed PDOs at 20 V.  At about 24.5 V in it
 * sits in the middle of the buck-boost band, for steady buck-boost tests
 * (2026-10-12). */
#define PD_SRC_PDO_24V_ENABLE       1u
#else
#define PD_SRC_PDO_24V_ENABLE       0u
#endif

/* =========================================================================
 * SECTION 1b: SPR PPS (plans/pps.md)
 * =========================================================================*/

/**
 * PD_SRC_APDO_PPS_ENABLE — Offer one SPR PPS APDO after the fixed PDOs
 * (CMake -DPD_BENCH_PPS=ON).  Its range is the Prog range of the highest
 * fixed PDO up to 20 V (USB PD R3.2 Table 2.2: 9V Prog 5-11 V, 15V Prog
 * 5-16 V, 20V Prog 5-21 V), at PD_SRC_MAX_CURRENT_MA.
 * In a PPS contract the RDO operating current is the regulator's current
 * limit (Current Limit mode, regulator_ccm_ilim_ma), in CCM and DCM; the
 * CCM setting is left as it is (auto: a fast drop in V_out needs DCM).
 * pd_vbus.c sets it up and restores the fixed-contract limit after.
 */
#if defined(PD_BENCH_PPS) && (PD_BENCH_PPS)
#define PD_SRC_APDO_PPS_ENABLE      1u
#else
#define PD_SRC_APDO_PPS_ENABLE      0u
#endif
#define PD_PPS_MIN_MV               5000u
#define PD_PPS_MAX_MV                                                    \
    (PD_SRC_PDO_20V_ENABLE ? 21000u :                                    \
     PD_SRC_PDO_15V_ENABLE ? 16000u : 11000u)
#define PD_PPS_MAX_MA               PD_SRC_MAX_CURRENT_MA

/**
 * PD_PPS_CL_MIN_MA — iPpsCLMin: a PPS request for less is accepted with
 * this limit (the spec's "Should reject" is not taken: the bench sink asks
 * for what its test needs).  pd_pps_cl_min_ma (pd_policy.c) is the runtime
 * copy; a bench run may lower it over SWD (bu mem write pd_pps_cl_min_ma)
 * to test Current Limit with a lighter load.
 */
#define PD_PPS_CL_MIN_MA            1000u

/**
 * PD_PPS_SHUTDOWN_PERMILLE / _MS — vPpsShutdown: V_out under this fraction
 * of the APDO minimum for _MS while in Current Limit ends the contract with
 * a Hard Reset (spec: 0.85-0.95 x the minimum, "May").  The regulator's
 * relative UVP (50 % of the setpoint) is replaced in CL by
 * PD_PPS_UVP_PERMILLE of the minimum, below this, so the Hard Reset comes
 * first.
 */
#define PD_PPS_SHUTDOWN_PERMILLE    900u
#define PD_PPS_SHUTDOWN_MS          10u
#define PD_PPS_UVP_PERMILLE         700u

/**
 * PD_PPS_LARGE_BUDGET_MS / PD_PPS_SMALL_BUDGET_MS — PS_RDY for a PPS step
 * is due tPpsSrcTransLarge (275 ms) or, for steps up to vPpsSmallStep
 * (500 mV), tPpsSrcTransSmall (25 ms) after the Accept's GoodCRC, once V_out
 * is within vPpsNew (5 %) or the supply is in CL.  These are the waits in
 * SetProfile; what the PE spends before it is measured on CC1.
 */
#define PD_PPS_LARGE_BUDGET_MS      240u
#define PD_PPS_SMALL_BUDGET_MS      22u
#define PD_PPS_SMALL_STEP_MV        500u

/* =========================================================================
 * SECTION 2: EPR
 * =========================================================================*/

/**
 * PD_EPR_ENABLE — Advertise EPR Mode Capable (PDO 1 bit 23) and enable the
 * EPR source state machine (DPM_Settings.PE_PD3_Support.Is_EPR_Supported_SRC).
 * Has no effect unless the USB-PD core library defines USBPDCORE_EPR
 * (STM32 USB-PD core >= v5.0.0; this tree has V5.4.1, PD3_FULL, which does:
 * Middlewares/ST/STM32_USBPD_Library/Core/Release_Notes.md).
 */
#define PD_EPR_ENABLE               1u

/**
 * PD_EPR_PDO_28V_ENABLE — Offer a 28 V fixed EPR PDO (object position 8).
 * Value  : 0, or 1 with CMake -DPD_BENCH_EPR_28V=ON (bench only).  With 0,
 *          EPR_Source_Capabilities carries only the SPR PDOs and VBUS never
 *          exceeds the highest SPR PDO.
 * Before it becomes a default, all of these must hold:
 *   - the regulator holds 28 V at PD_EPR_28V_CURRENT_MA without tripping
 *     SW_OVP (boost starts rang to 36-38 V in runs 32/33, 2026-10).  Done
 *     on the bench: 137 W from the 28 V / 5 A contract for 4 x 8 min with no
 *     fault (bench/results/2026-12-09/soak-fan), 140 W staircase 2026-12-12.
 *   - every part on VBUS is rated for >= 34 V (28 V x 1.2).  The power board
 *     was designed with parts of at least 60 V (part numbers not verified).
 *   - the cable is a 5 A EPR cable with an e-marker, and VCONN works
 *     (PD_VCONN_ENABLE), otherwise the library refuses EPR entry anyway.
 *     The Apple 240 W cable passes on both CC lines (2026-10-07 CC2,
 *     2026-10-11 CC1).
 *   - the transition-time checks below pass.
 */
#if defined(PD_BENCH_EPR_28V) && (PD_BENCH_EPR_28V)
#define PD_EPR_PDO_28V_ENABLE       1u
#else
#define PD_EPR_PDO_28V_ENABLE       0u
#endif
/* 5 A from 2026-12-07 (user): the QT Py buck load with a 1 ohm / 100 W ballast
 * is the only VBUS load (the 25 ohm is off); 3 A capped it at 67 W.  The
 * charger delivered 76 W at 28 V / 2.7 A that day.  EPR entry already needs the
 * 5 A e-marked cable (above). */
#define PD_EPR_28V_CURRENT_MA       5000u

/* Fixed contracts: the regulator's current limit is the contracted PDO's
 * current (pd_vbus.c fixed_ilim, 2026-12-08, user: "5 A, raise the latch"),
 * at most this.  The SW_OCP latch (CCM_OCP_MA_DEFAULT) sits at ID_MON's full
 * scale less its swing, 5500 - 150 = 5350 mA (ADC_ID_FULL_SCALE_MA,
 * CCM_OCP_FS_SWING_MA), so 5 A leaves about 0.35 A for transients.  5 A is
 * the board's 100 W rating (regulator_config.h, the CCM limit notes). */
#define PD_FIXED_ILIM_MAX_MA        5000u

/**
 * PD_EPR_PDO_36V_ENABLE / PD_EPR_PDO_48V_ENABLE — 36 and 48 V fixed EPR PDOs
 * (the next object positions after 28 V), each behind its own bench option
 * (CMake -DPD_BENCH_EPR_36V=ON, -DPD_BENCH_EPR_48V=ON), enabled in order
 * (plans/epr-bringup.md).  On top of the 28 V conditions:
 *   - 48 V needs every part on VBUS rated >= 58 V; the power board's are
 *     60 V by design (unverified), R27 dissipates 123 mW at 48 V.
 *   - the QT Py load's VIN tap (9.78:1) passes 3.3 V at 32 V and IC8
 *     (L6983) is a 38 V part: risk accepted for the bench (2026-10-11).
 *   - boost in DCM delivers at most L I_pk^2 V_out / (2 (V_out - V_in)) f
 *     at the DCM_MAX_PEAK_MA_BOOST limit (10 A since 2026-10-15): 94 W at
 *     48 V from 24 V, before losses.  Boost CCM (CCM_BOOST_ENABLE_DEFAULT,
 *     since 2026-11) is not bound by that; neither voltage has run in it.
 *   - 36 V was BLOCKED on 2026-10-12: VD_MON under-read above about 20 V (D3's
 *     3.4 V clamp leaked; with the ADC at 36.0 V the scope read 42.3 V at TP2).
 *     D3 is off and VD_MON is recalibrated; 36 V was burst on 2026-10-15.
 *   - 48 V is not blocked: it ran on 2026-10-12 with the meter at 47.0 V (no
 *     ADC pair recorded; the sense is the same as OVP's).
 *   - 36 and 48 V run with the time cap below and are not left unattended
 *     until the 36 V oscillation (about 3.9 kHz with the rectifier on) is
 *     resolved and the power dissipation is measured (2026-10-16; no 36 or
 *     48 V run is recorded since, plans/240w-roadmap.md).
 */
#if defined(PD_BENCH_EPR_36V) && (PD_BENCH_EPR_36V)
#define PD_EPR_PDO_36V_ENABLE       1u
#else
#define PD_EPR_PDO_36V_ENABLE       0u
#endif
#if defined(PD_BENCH_EPR_48V) && (PD_BENCH_EPR_48V)
#define PD_EPR_PDO_48V_ENABLE       1u
#else
#define PD_EPR_PDO_48V_ENABLE       0u
#endif
/* 3 A: chosen for the 25 ohm resistor (1.92 A at 48 V), not revisited for
 * the QT Py load because neither voltage has run on it. */
#define PD_EPR_36V_CURRENT_MA       3000u
#define PD_EPR_48V_CURRENT_MA       3000u

/**
 * PD_EPR_AVS_ENABLE — Offer one EPR AVS APDO after the fixed EPR PDOs
 * (CMake -DPD_BENCH_EPR_AVS=ON, needs PD_BENCH_EPR_28V), 2026-12-10, for a
 * continuous 15-28 V sweep (user).  USB PD R3.2 Table 6.13: min and max in
 * 100 mV units, PDP in 1 W units.  The sink asks for a voltage in 100 mV steps
 * (RDO Table 6.26, 25 mV units with the two LSBs 0) and an operating current;
 * the source may supply up to PDP / V, at most the 5 A cable.
 *   - An AVS contract runs like a fixed one (no Current Limit mode, no
 *     tPPSTimeout: EPR keeps it alive with EPR_KeepAlive): the regulator's
 *     limit is min(PD_EPR_AVS_MAX_MA, PDP / V) (pd_policy_contract_ilim_ma).
 *   - The spec ties the APDO's maximum to the highest fixed EPR PDO (28 V for a
 *     140 W PDP).  This bench may also offer 36/48 V fixed; the AVS stays at
 *     28 V, the range the sweep needs.
 *   - Steps of up to 1 V are due in tAvsSrcTransSmall (50 ms), larger ones in
 *     tAvsSrcTransLarge (700 ms); the EPR transition budget covers both.
 */
#if defined(PD_BENCH_EPR_AVS) && (PD_BENCH_EPR_AVS)
#define PD_EPR_AVS_ENABLE           1u
#else
#define PD_EPR_AVS_ENABLE           0u
#endif
#define PD_EPR_AVS_MIN_MV           15000u
#define PD_EPR_AVS_MAX_MV           28000u
#define PD_EPR_AVS_PDP_W            140u
#define PD_EPR_AVS_MAX_MA           5000u

/**
 * PD_BENCH_HIGH_V_MV / PD_BENCH_HIGH_V_MAX_MS — Time cap for contracts above
 * PD_BENCH_HIGH_V_MV (2026-10-15).  A contract above the threshold that
 * lasts longer than PD_BENCH_HIGH_V_MAX_MS ends in a Hard Reset (back to
 * vSafe5V; the bench sink does not re-enter EPR on its own).  0 ms turns it
 * off.  It was set for the 25 ohm / 25 W resistor (52 W at 36 V and 92 W at
 * 48 V only in bursts), off since 2026-12-07; it stays on with 36 V as the
 * unattended-run backstop above.  The QT Py load limits its own power.
 */
#define PD_BENCH_HIGH_V_MV          28000u
#if PD_EPR_PDO_36V_ENABLE
#define PD_BENCH_HIGH_V_MAX_MS      2000u
#else
#define PD_BENCH_HIGH_V_MAX_MS      0u
#endif

/* =========================================================================
 * SECTION 3: VCONN
 *
 * The STM32G4 UCPD cannot source VCONN; it needs a 5 V switch per CC line.
 * The bench rig wires the receptacle CC pins straight to the Nucleo UCPD
 * pins (PB6 = CC1, PB4 = CC2) and adds one NPN -> PNP high-side switch per
 * line from +5V.  Enabled by the CMake option PD_VCONN (adds _VCONN_SUPPORT
 * and PD_VCONN_ENABLE=1).
 *
 * NUCLEO-G474RE header positions (Arduino names from the stm32duino
 * NUCLEO_G474RE variant; Morpho numbering is the Nucleo-64 layout):
 *   CC1   PB6  Arduino D10 = CN5-3,  Morpho CN10-17
 *   CC2   PB4  Arduino D5  = CN9-6,  Morpho CN10-27
 *   VCONN on CC1 enable  PA7  Arduino D11 = CN5-4,  Morpho CN10-15
 *   VCONN on CC2 enable  PB5  Arduino D4  = CN9-5,  Morpho CN10-29
 * Each enable sits on the Morpho pin next to the CC pin it switches.
 * Both are final.ioc outputs (labels VCONN_CC1_EN, VCONN_CC2_EN; main.h),
 * driven low by MX_GPIO_Init in every build.  GPIO high -> NPN on -> PNP
 * on -> +5V on that CC line.  pd_vbus.c never drives both high.
 * =========================================================================*/
#ifndef PD_VCONN_ENABLE
#define PD_VCONN_ENABLE             0u
#endif

/* =========================================================================
 * SECTION 4: VBUS path timing
 * =========================================================================*/

/**
 * PD_VBUS_DISCHARGE_MS — Time OUTPUT_DIS is held after the output switch
 * opens before VBUS is reported at vSafe0V.  VBUS after the output switch
 * has no ADC channel on this board (VD_MON is before Q5/Q6), so vSafe0V is
 * a timed estimate, not a measurement.
 * Units  : ms.  Spec: tSafe0V max 650 ms.
 */
#define PD_VBUS_DISCHARGE_MS        100u

/**
 * PD_VBUS_TOLERANCE_PCT — |V_out - contract| window for "VBUS in range"
 * before PS_RDY is sent.  Spec vSrcNew: +/-5 %.
 */
#define PD_VBUS_TOLERANCE_PCT       5u

/**
 * PD_VBUS_LOST_PCT / PD_VBUS_LOST_MS — Regulation lost after PS_RDY
 * (2026-10-15).  When V_out stays more than PD_VBUS_LOST_PCT under the
 * regulator's commanded setpoint (which follows the slew, so ramps do not
 * count) for PD_VBUS_LOST_MS while a contract is in place, the source sends
 * a Hard Reset rather than keep claiming a voltage it cannot hold: 28 V into
 * 25 ohm collapsed to 22 V in boost after PS_RDY.
 */
#define PD_VBUS_LOST_PCT            8u
#define PD_VBUS_LOST_MS             200u

/**
 * PD_SPR_TRANSITION_BUDGET_MS / PD_EPR_TRANSITION_BUDGET_MS — How long the
 * source may take to reach a new voltage before PS_RDY.  The sink's
 * tPSTransition is 450 ms min (SPR) and 830 ms min (EPR); the PE has
 * already spent up to tSrcTransition (35 ms) before SetupNewPower.  The EPR
 * budget applies to every request made in EPR mode, SPR positions included
 * (usbpd_pwr_if.c).
 */
#define PD_SPR_TRANSITION_BUDGET_MS 400u
#define PD_EPR_TRANSITION_BUDGET_MS 750u

/** Setpoint slew of the regulator, up and down, mV per ms (regulator.c
 *  step 4a). */
#define PD_SLEW_UP_MV_PER_MS \
    ((SETPOINT_SLEW_UP_MV_PER_CYCLE) * (PID_EXECUTION_RATE_HZ) / 1000u)
#define PD_SLEW_DOWN_MV_PER_MS \
    ((SETPOINT_SLEW_DOWN_MV_PER_CYCLE) * (PID_EXECUTION_RATE_HZ) / 1000u)

/** Worst-case time to slew from vSafe5V to V (a request can follow a Hard
 *  Reset, which always restarts at 5 V). */
#define PD_RAMP_FROM_5V_MS(mv)      (((mv) - 5000u) / PD_SLEW_UP_MV_PER_MS)

/** Time for the setpoint to come down from V to vSafe5V (EPR exit, or a
 *  sink dropping to 5 V).  VBUS follows only as fast as the load drains it
 *  until reverse pulses exist (plans/epr-bringup.md), so this bounds the
 *  setpoint, not the output. */
#define PD_RAMP_TO_5V_MS(mv)        (((mv) - 5000u) / PD_SLEW_DOWN_MV_PER_MS)

/* =========================================================================
 * Derived values and checks
 * =========================================================================*/

#define PD_SPR_MAX_MV                                                    \
    (PD_SRC_PDO_24V_ENABLE ? 24000u :                                    \
     PD_SRC_PDO_20V_ENABLE ? 20000u :                                    \
     PD_SRC_PDO_15V_ENABLE ? 15000u :                                    \
     PD_SRC_PDO_9V_ENABLE  ?  9000u : 5000u)

_Static_assert(PD_SRC_MAX_CURRENT_MA >= 100u && PD_SRC_MAX_CURRENT_MA <= 3000u,
               "PD_SRC_MAX_CURRENT_MA: 100..3000 mA (above 3 A needs a 5 A e-marked cable)");
_Static_assert(PD_EPR_28V_CURRENT_MA >= 100u && PD_EPR_28V_CURRENT_MA <= 5000u,
               "PD_EPR_28V_CURRENT_MA: 100..5000 mA");
_Static_assert(!PD_EPR_AVS_ENABLE || PD_EPR_PDO_28V_ENABLE, "PD_BENCH_EPR_AVS needs PD_BENCH_EPR_28V");
_Static_assert(PD_EPR_AVS_MIN_MV >= 15000u && PD_EPR_AVS_MIN_MV < PD_EPR_AVS_MAX_MV &&
               PD_EPR_AVS_MAX_MV <= 48000u && PD_EPR_AVS_MIN_MV % 100u == 0u && PD_EPR_AVS_MAX_MV % 100u == 0u,
               "EPR AVS range: 15 V minimum (R3.2 Table 6.13), 100 mV units");
_Static_assert(PD_EPR_AVS_MAX_MA <= PD_FIXED_ILIM_MAX_MA && PD_EPR_AVS_PDP_W <= 240u,
               "EPR AVS current within the fixed-contract limit, PDP <= 240 W");
_Static_assert(PD_FIXED_ILIM_MAX_MA >= PD_EPR_28V_CURRENT_MA && PD_FIXED_ILIM_MAX_MA <= 5000u,
               "PD_FIXED_ILIM_MAX_MA: the largest fixed PDO current .. 5000 mA (ID_MON full scale about 5.3 A)");
/* PD_BENCH_15V / PD_BENCH_20V (bench options).  At the old 20 V/s up-slew
 * 15 and 20 V had to be reached in steps (5 -> 9 -> 15 -> 20 V); at 80 V/s
 * (2026-10-11) 5 -> 20 V takes 188 ms, so every SPR PDO is reachable
 * straight from 5 V and the general checks below cover them. */
#if defined(PD_BENCH_20V) && (PD_BENCH_20V) && !(defined(PD_BENCH_15V) && (PD_BENCH_15V))
#error "PD_BENCH_20V needs PD_BENCH_15V"
#endif
_Static_assert(PD_RAMP_FROM_5V_MS(PD_SPR_MAX_MV) <= PD_SPR_TRANSITION_BUDGET_MS,
               "highest SPR PDO cannot be reached from 5 V within tPSTransition at "
               "SETPOINT_SLEW_UP_MV_PER_CYCLE; the sink would Hard Reset. Raise the "
               "regulator up-slew (bench-validate overshoot first) or drop the PDO");
_Static_assert(PD_RAMP_TO_5V_MS(PD_SPR_MAX_MV) <= PD_SPR_TRANSITION_BUDGET_MS,
               "the setpoint cannot come down from the highest SPR PDO to 5 V within "
               "tPSTransition at SETPOINT_SLEW_DOWN_MV_PER_CYCLE");
_Static_assert(!PD_EPR_PDO_28V_ENABLE ||
               PD_RAMP_FROM_5V_MS(28000u) <= PD_EPR_TRANSITION_BUDGET_MS,
               "28 V cannot be reached from 5 V within EPR tPSTransition at "
               "SETPOINT_SLEW_UP_MV_PER_CYCLE");
_Static_assert(!PD_EPR_PDO_28V_ENABLE ||
               PD_RAMP_TO_5V_MS(28000u) <= PD_EPR_TRANSITION_BUDGET_MS,
               "the setpoint cannot come down from 28 V to 5 V within EPR "
               "tPSTransition at SETPOINT_SLEW_DOWN_MV_PER_CYCLE");
_Static_assert(!PD_EPR_PDO_28V_ENABLE || 28000u * 110u / 100u < OVP_ABSOLUTE_MV,
               "28 V EPR PDO with its relative OVP must stay under OVP_ABSOLUTE_MV");
#if (defined(PD_BENCH_EPR_36V) && (PD_BENCH_EPR_36V)) && !(defined(PD_BENCH_EPR_28V) && (PD_BENCH_EPR_28V))
#error "PD_BENCH_EPR_36V needs PD_BENCH_EPR_28V"
#endif
#if (defined(PD_BENCH_EPR_48V) && (PD_BENCH_EPR_48V)) && !(defined(PD_BENCH_EPR_36V) && (PD_BENCH_EPR_36V))
#error "PD_BENCH_EPR_48V needs PD_BENCH_EPR_36V"
#endif
#define PD_EPR_MAX_MV                                                    \
    (PD_EPR_PDO_48V_ENABLE ? 48000u :                                    \
     PD_EPR_PDO_36V_ENABLE ? 36000u :                                    \
     PD_EPR_PDO_28V_ENABLE ? 28000u : PD_SPR_MAX_MV)
_Static_assert(PD_RAMP_FROM_5V_MS(PD_EPR_MAX_MV) <= PD_EPR_TRANSITION_BUDGET_MS,
               "highest EPR PDO cannot be reached from 5 V within EPR tPSTransition");
_Static_assert(PD_RAMP_TO_5V_MS(PD_EPR_MAX_MV) <= PD_EPR_TRANSITION_BUDGET_MS,
               "the setpoint cannot come down from the highest EPR PDO to 5 V within "
               "EPR tPSTransition");
_Static_assert(PD_EPR_MAX_MV * OVP_RELATIVE_PCT / 100u <= OVP_ABSOLUTE_MV,
               "highest EPR PDO with its relative OVP must stay at or under OVP_ABSOLUTE_MV");
_Static_assert(PD_EPR_MAX_MV <= SETPOINT_MAX_MV, "EPR PDO above SETPOINT_MAX_MV");
_Static_assert(!PD_SRC_APDO_PPS_ENABLE || PD_SRC_PDO_9V_ENABLE,
               "the PPS APDO needs at least the 9 V fixed PDO (Table 2.2)");
_Static_assert(!PD_SRC_APDO_PPS_ENABLE ||
               PD_RAMP_FROM_5V_MS(PD_PPS_MAX_MV) <= PD_PPS_LARGE_BUDGET_MS,
               "the PPS maximum cannot be reached from 5 V within tPpsSrcTransLarge");
_Static_assert(!PD_SRC_APDO_PPS_ENABLE ||
               PD_PPS_SMALL_STEP_MV / PD_SLEW_UP_MV_PER_MS + 10u <= PD_PPS_SMALL_BUDGET_MS,
               "a 500 mV PPS step plus the 10 ms in-range filter misses tPpsSrcTransSmall");
_Static_assert(!PD_SRC_APDO_PPS_ENABLE || PD_PPS_MAX_MV <= SETPOINT_MAX_MV,
               "PPS maximum above SETPOINT_MAX_MV");
_Static_assert(PD_PPS_MIN_MV >= SETPOINT_MIN_MV, "PPS minimum under SETPOINT_MIN_MV");
_Static_assert(PD_PPS_CL_MIN_MA <= PD_PPS_MAX_MA, "iPpsCLMin above the APDO current");
_Static_assert(PD_SPR_MAX_MV <= SETPOINT_MAX_MV, "PDO above SETPOINT_MAX_MV");

#endif /* PD_BENCH_CONFIG_H */
