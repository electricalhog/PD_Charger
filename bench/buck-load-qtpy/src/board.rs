//! How the QT Py RP2040 connects to the 20 V buck converter.
//!
//! Pin numbers are the QT Py port of the buck firmware, the code that last
//! ran this hardware: electricalhog/_20v_Buck_Converter, branch
//! `electronic_load`, `_20v_Buck_Converter.h` (commit 2f670d1 "Adapt pins
//! for QTPy").  The QT Py is wired straight to the buck's controller
//! footprint.  The Datalore-IP-rp2040 adapter in electricalhog/20v-buck-converter
//! was never built, so its GPIO0..6 map does not apply.  Buck nets are from
//! that repo's `20v_Buck_Converter.sch`.
//!
//! | Signal       | QT Py     | RP2040    | Buck net                                   |
//! |--------------|-----------|-----------|--------------------------------------------|
//! | PWM phases 1+3 | MI      | GPIO4     | PWM_1 and PWM_3 paralleled (slice 2 A), parked low |
//! | DISABLE 1+3  | RX        | GPIO5     | DISABLE_1 and DISABLE_3 paralleled, parked high |
//! | PWM phase 2  | SCK       | GPIO6     | PWM_2 (slice 3 A), the phase this load runs|
//! | DISABLE 2    | MO        | GPIO3     | DISABLE_2                                  |
//! | FAN          | TX        | GPIO20    | FAN_ENABLE (Q8 -> Q7, fan on the 12 V rail)|
//! | V tap        | A3        | GPIO26    | VIN (HV side), port INPUT_TAP, ADC0        |
//! | V tap        | A2        | GPIO27    | +OUT (LV side), port OUTPUT_TAP, ADC1      |
//! | I_SENSE      | A1        | GPIO28    | port: CURRENT_TAP, ADC2                    |
//! | Temperature  | A0        | GPIO29    | port: TEMP_TAP, ADC3                       |
//! | Link SDA/SCL | STEMMA QT | GPIO22/23 | I2C1 (was the port's rotary encoder)       |
//! | (none)       | SDA, SCL  | GPIO24/25 | header pins unpopulated                    |
//!
//! Phase 2 alone is what the port ran below 5 A (`output_enable(0b010)`).
//! The port's table still lists phase 1 on GPIO24/25.  A PWM output on this
//! QT Py died, and phase 1 was moved onto phase 3's pins (user, 2026-10-06):
//! MI drives both PWM inputs and RX both DISABLE inputs, so they park and
//! enable together.  The taps were checked on the bench (VIN back-fed to
//! 2.65 V read on GPIO26, +OUT at 0.1 V on GPIO27).
//!
//! **Phase stages** (load_control::Stages, the port's `write_pwm`): stage 1 =
//! phase 2 alone (port: below 5 A), stage 2 = phases 1+3, the MI/RX pair
//! (port: 5-10 A, `0b101`), stage 3 = all three (port: above 10 A).  Only the
//! `multi-phase` build switches the pair; slice 2 (the pair) runs half a
//! period behind slice 3 (phase 2).  The port's current sense on GPIO28 is
//! the total output current (it staged and tripped at 80 A on it).
//!
//! **Gate drivers.** Each phase has a TI dual driver: channel A (high side,
//! referenced to the phase node) takes PWM, channel B (low side) takes PWM
//! through an inverter.  PWM high = high side on, PWM low = low side on.
//! DISABLE high turns both outputs off; DISABLE is pulled low inside the
//! driver, so a floating or low DISABLE *enables* it.  The RP2040 resets with
//! every pad pulled down: whenever this firmware is not driving the pins
//! (reset, BOOTSEL, flashing) and the 12 V gate rail is up, all three low-side
//! FETs are on and +OUT is shorted through 1 uH per phase.  The gate rail
//! comes from VIN (IC8, L6983, about 11.9 V), so the QT Py may only reset with
//! VIN low and +OUT discharged (see `bootsel_allowed` in main.rs).
//!
//! **Supplies.** The QT Py's 3V3 drives the buck's 3V3 rail (driver inputs,
//! inverter, current amplifier) and back-feeds VIN to about 2.7 V through
//! IC7's high-side body diode, so VIN never reads 0 while the QT Py is on USB.

/// The DISABLE wiring of both phases driven from MI (GPIO4) is known: RX
/// (GPIO5), parked high with them (user, 2026-10-06).  Set false if the
/// wiring changes again; the power-stage build then refuses to compile.
#[cfg_attr(not(feature = "power-stage"), allow(dead_code))]
pub const SHARED_PHASE_DISABLE_CONFIRMED: bool = true;

#[cfg(feature = "power-stage")]
const _: () = assert!(
    SHARED_PHASE_DISABLE_CONFIRMED,
    "power-stage: confirm the DISABLE wiring of the phases sharing MI (GPIO4) first (board.rs)"
);

/// ADC reference (QT Py RP2040 ADC_AVDD = 3.3 V) [mV], 12-bit ADC.
pub const ADC_REF_MV: f32 = 3300.0;
pub const ADC_FULL_SCALE: f32 = 4096.0;

/// Voltage taps [ADC counts per volt, 12-bit].  The 3.3k/330 dividers are
/// 11.0 nominal (124 counts/V); the port used 118.5 for both.
/// - VIN: against the charger's own V_out at a 20 V contract (19.95-19.99 V,
///   1-2.3 A, cable drop not removed), 2026-12-07: the port's scale read
///   1.0886 low.  At 28 V on 2026-12-08 it read 27.73-27.76 V, steady, with
///   the charger's own reading at 27.84-28.27 V: not changed.
/// - +OUT: against the scope on the resistor's terminals (CH1, 2.6-8.3 V,
///   1 ohm, stages 1 and 2), 2026-12-08, least squares: V = (raw - 24.4) /
///   109.1, within 0.07 V.  V_out is the resistor's voltage: the lead drop
///   scales with V here, so it sits in the gain.  The zero is above the ADC's
///   own (12.5 counts at 0 V), so +OUT reads 0 below about 0.1 V.
///   (2026-12-07: 111.2, no zero.)
pub const VIN_COUNTS_PER_V: f32 = 108.9;
pub const VOUT_COUNTS_PER_V: f32 = 109.1;
pub const VOUT_ZERO_COUNTS: f32 = 24.4;

/// Current sense [counts per amp] for each phase stage (index = stages - 1).
/// The sense gain depends on which phases run, cause unknown (one shunt R6
/// after all three inductors on the schematic).  Against the current through
/// the 1 ohm (scope CH1 / 1.00 ohm):
/// - stage 1 (phase 2): 2026-12-07, the port's 36.5 read 0.718 of it at
///   4.09 A, so 26.2.  2026-12-08: 26.2 reads 0.975-1.019 at 2.6-4.3 A.
/// - stage 2 (phases 1+3): 2026-12-08, 16.8 read 0.917-0.934 of CH1 / 1 ohm
///   at 5.4-8.3 A, so 15.5; then 15.5 read 0.989 of the user's ammeter in
///   the resistor loop at 8.28 A, so 15.3.
/// - stage 3 (all): 2026-12-08, the first two periods after the hand-over
///   at 9.3 A (`trip` snapshot) read 212-218 counts (15.5 read 14 A there
///   and tripped).  Steady steps at 23.0 against the user's ammeter in the
///   resistor loop (9.07, 9.57, 10.04, 10.35 A) read 1.009, 1.033, 1.061,
///   1.076: not proportional, so 24.0, the mean (within 3.5 % from 9 to
///   10.4 A).
/// The ammeter and CH1 put the hot 1 ohm at 1.0155 ohm (1.009 at 70 W), so
/// CH1 / 1.00 ohm reads about 1.5 % high: stage 1 (26.2) is on that basis.
/// The zero is measured at run time while every driver is disabled.
pub const I_COUNTS_PER_A: [f32; 3] = [26.2, 15.3, 24.0];

/// PWM period TOP + 1 = 285 counts at 125 MHz = 438.6 kHz, the port's
/// MAX_DUTY (120000 / FREQUENCY 420).
#[cfg_attr(not(feature = "power-stage"), allow(dead_code))]
pub const PWM_TOP: u16 = 284;

/// DISABLE lines (GPIO3 phase 2, GPIO5 phases 1+3) for the panic handler's
/// raw SIO writes.
pub const DISABLE_MASK: u32 = (1 << 3) | (1 << 5);
pub const DISABLE_GPIOS: [usize; 2] = [3, 5];

pub fn pin_mv(raw: f32) -> f32 {
    raw * ADC_REF_MV / ADC_FULL_SCALE
}

pub fn vin_mv(raw: f32) -> u32 {
    (raw * 1000.0 / VIN_COUNTS_PER_V) as u32
}

pub fn vout_mv(raw: f32) -> u32 {
    // A negative float casts to 0.
    ((raw - VOUT_ZERO_COUNTS) * 1000.0 / VOUT_COUNTS_PER_V) as u32
}

/// Output current with `stages` phase stages switching (0 = off: stage 1's
/// scale, the current is zero anyway).
pub fn amps_ma(raw: f32, zero: f32, stages: u8) -> i32 {
    let k = I_COUNTS_PER_A[(stages.clamp(1, 3) - 1) as usize];
    ((raw - zero) * 1000.0 / k) as i32
}

/// Duty [0.1 %] -> PWM compare value, first-order dithered across control
/// periods.  One compare count is 1/285 of the period (74 mV of V_out at
/// 21 V in, 0.74 W at 5 V into 1 Ω); alternating between neighbouring counts
/// gives the 0.1 % duty on average, filtered by R·C_out (8.4 ms at 1 Ω).
#[cfg_attr(not(feature = "power-stage"), allow(dead_code))]
pub fn compare_dithered(duty_permille: u16, acc: &mut f32) -> u16 {
    let exact = duty_permille as f32 * (PWM_TOP as f32 + 1.0) / 1000.0;
    let mut whole = exact as u16;
    *acc += exact - whole as f32;
    if *acc >= 1.0 {
        *acc -= 1.0;
        whole += 1;
    }
    whole.min(PWM_TOP + 1)
}
