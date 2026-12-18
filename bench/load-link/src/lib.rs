//! Command and telemetry of the bench buck load (QT Py RP2040).
//!
//! The host (`bu load`) sends commands over the QT Py's USB console as
//! `key=value` text (`buck-load-qtpy/src/console.rs`) at about
//! [`COMMAND_PERIOD_MS`]; the load drops to OFF (and latches `Watchdog` if it
//! was running) when none arrives for [`WATCHDOG_MS`].
//!
//! The binary frames below were the I2C link to the PD sink (target at
//! [`ADDRESS`], dropped 2026-10-06: the QT Py's STEMMA pads cannot drive the
//! bus).  They are kept, host-tested, as the definition of the fields; both
//! end in a CRC-8 (poly 0x07, init 0, SMBus PEC without the address byte).
//! Multi-byte fields are little-endian.  Version 2 (2026-12-07): 32-bit power
//! fields (the 1 Ω ballast goes past 65.5 W), ballast and phase selection.
#![no_std]

/// 7-bit I2C address of the load.
pub const ADDRESS: u8 = 0x55;
pub const VERSION: u8 = 3;
pub const REG_COMMAND: u8 = 0x10;
pub const REG_TELEMETRY: u8 = 0x20;
pub const COMMAND_PERIOD_MS: u64 = 20;
pub const WATCHDOG_MS: u64 = 250;

pub fn crc8(data: &[u8]) -> u8 {
    let mut crc = 0u8;
    for &b in data {
        crc ^= b;
        for _ in 0..8 {
            crc = if crc & 0x80 != 0 { (crc << 1) ^ 0x07 } else { crc << 1 };
        }
    }
    crc
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum FrameError {
    Length,
    Version,
    Crc,
    /// A field holds a value with no meaning (ballast code, stage count).
    Field,
}

/// Which resistor sits on the buck's output.  Each has its own limits in
/// `load_control::Presets`; neither preset's limits can overload the other
/// resistor, so a wrong choice costs power, not hardware.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
#[repr(u8)]
pub enum Ballast {
    /// 10 Ω / 10 W (the original ballast).
    #[default]
    R10 = 0,
    /// 1 Ω / 100 W (from 2026-12-07).
    R1 = 1,
}

impl Ballast {
    pub fn from_u8(v: u8) -> Option<Self> {
        match v {
            0 => Some(Self::R10),
            1 => Some(Self::R1),
            _ => None,
        }
    }

    /// From the nominal resistance in ohms, the console's `ballast=` value.
    pub fn from_ohms(ohms: u32) -> Option<Self> {
        match ohms {
            10 => Some(Self::R10),
            1 => Some(Self::R1),
            _ => None,
        }
    }

    pub fn ohms(self) -> u32 {
        match self {
            Self::R10 => 10,
            Self::R1 => 1,
        }
    }
}

/// Most phase stages the load may use (the buck firmware's own staging):
/// 1 = phase 2 alone, 2 = phases 1+3 (one PWM pin pair), 3 = all three.
pub const MAX_STAGES: u8 = 3;

/// Host -> load.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Command {
    /// Incremented by the host on every command; the load echoes the last one.
    pub seq: u8,
    /// Run toward `p_mw`.  False = gate drivers disabled, target 0.
    pub arm: bool,
    /// Clear a latched fault (honored only while `arm` is false).
    pub clear_fault: bool,
    /// The resistor on the output.  Takes effect when the load arms; a
    /// change while running disarms for one period.
    pub ballast: Ballast,
    /// Most phase stages the load may switch (1..=3; 0 is taken as 1).
    pub max_stages: u8,
    /// Power target [mW]: into the ballast, or at the source when
    /// `p_at_source` (the load converts it through its efficiency curve).
    pub p_mw: u32,
    /// `p_mw` is the source's power (the charger's output), not the ballast's.
    pub p_at_source: bool,
    /// Contract operating current the input must stay under [mA].
    pub limit_ma: u16,
    /// Contract voltage [mV].
    pub contract_mv: u16,
    /// Input voltage below which the load faults (source sagging) [mV].
    pub vin_min_mv: u16,
}

impl Command {
    pub const LEN: usize = 14;

    /// `max_stages` clamped to 1..=MAX_STAGES.
    pub fn stages_allowed(&self) -> u8 {
        self.max_stages.clamp(1, MAX_STAGES)
    }

    pub fn encode(&self) -> [u8; Self::LEN] {
        let mut b = [0u8; Self::LEN];
        b[0] = VERSION;
        b[1] = self.seq;
        b[2] = (self.arm as u8)
            | ((self.clear_fault as u8) << 1)
            | ((self.ballast as u8 & 0x3) << 2)
            | ((self.max_stages & 0x3) << 4)
            | ((self.p_at_source as u8) << 6);
        b[3..7].copy_from_slice(&self.p_mw.to_le_bytes());
        b[7..9].copy_from_slice(&self.limit_ma.to_le_bytes());
        b[9..11].copy_from_slice(&self.contract_mv.to_le_bytes());
        b[11..13].copy_from_slice(&self.vin_min_mv.to_le_bytes());
        b[13] = crc8(&b[..13]);
        b
    }

    pub fn decode(b: &[u8]) -> Result<Self, FrameError> {
        if b.len() != Self::LEN {
            return Err(FrameError::Length);
        }
        if crc8(&b[..13]) != b[13] {
            return Err(FrameError::Crc);
        }
        if b[0] != VERSION {
            return Err(FrameError::Version);
        }
        let u16_at = |i: usize| u16::from_le_bytes([b[i], b[i + 1]]);
        Ok(Self {
            seq: b[1],
            arm: b[2] & 1 != 0,
            clear_fault: b[2] & 2 != 0,
            ballast: Ballast::from_u8((b[2] >> 2) & 0x3).ok_or(FrameError::Field)?,
            max_stages: (b[2] >> 4) & 0x3,
            p_at_source: b[2] & 0x40 != 0,
            p_mw: u32::from_le_bytes([b[3], b[4], b[5], b[6]]),
            limit_ma: u16_at(7),
            contract_mv: u16_at(9),
            vin_min_mv: u16_at(11),
        })
    }
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
#[repr(u8)]
pub enum State {
    /// Gate drivers disabled, waiting to be armed.
    #[default]
    Off = 0,
    /// Armed and switching toward the target.
    Running = 1,
    /// Latched; needs `clear_fault` with `arm` false.
    Fault = 2,
    /// Built without the `power-stage` feature: telemetry only.
    NoPowerStage = 3,
}

impl State {
    pub fn from_u8(v: u8) -> Self {
        match v {
            1 => Self::Running,
            2 => Self::Fault,
            3 => Self::NoPowerStage,
            _ => Self::Off,
        }
    }

    pub fn name(self) -> &'static str {
        match self {
            Self::Off => "off",
            Self::Running => "running",
            Self::Fault => "fault",
            Self::NoPowerStage => "no_power_stage",
        }
    }
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
#[repr(u8)]
pub enum Fault {
    #[default]
    None = 0,
    /// No valid command for WATCHDOG_MS while running.
    Watchdog = 1,
    /// V_in fell under vin_min_mv: the source is current-limiting or faulting.
    VinSag = 2,
    /// V_in under 4 V while armed: Hard Reset or detach.
    VbusLost = 3,
    /// Estimated input current over the contract limit.
    InputOverCurrent = 4,
    /// Measured output current over the ballast's or the active stage's limit.
    OutputOverCurrent = 5,
    /// V_out over the ballast voltage limit.
    OutputOverVoltage = 6,
    /// The measured V_out / I_out is not the selected ballast (factor 2 either
    /// way): the wrong resistor, an open lead, or a bad current sense.
    BallastMismatch = 7,
}

impl Fault {
    pub fn from_u8(v: u8) -> Self {
        match v {
            1 => Self::Watchdog,
            2 => Self::VinSag,
            3 => Self::VbusLost,
            4 => Self::InputOverCurrent,
            5 => Self::OutputOverCurrent,
            6 => Self::OutputOverVoltage,
            7 => Self::BallastMismatch,
            _ => Self::None,
        }
    }

    pub fn name(self) -> &'static str {
        match self {
            Self::None => "none",
            Self::Watchdog => "watchdog",
            Self::VinSag => "vin_sag",
            Self::VbusLost => "vbus_lost",
            Self::InputOverCurrent => "input_over_current",
            Self::OutputOverCurrent => "output_over_current",
            Self::OutputOverVoltage => "output_over_voltage",
            Self::BallastMismatch => "ballast_mismatch",
        }
    }
}

/// Load -> host.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Telemetry {
    /// Last accepted Command::seq.
    pub seq: u8,
    pub state: State,
    pub fault: Fault,
    /// The ballast the limits are for (the one armed with, else the last command's).
    pub ballast: Ballast,
    /// Phase stages switching (0 while disabled).
    pub stages: u8,
    pub vin_mv: u16,
    pub vout_mv: u16,
    /// Output current from the buck's current sense; coarse below ~1 A.
    pub iout_ma: i16,
    /// Output power from V_out^2 / R_ballast [mW].
    pub pout_mw: u32,
    /// Output power from V_out · I_out [mW], the cross-check on the resistor value.
    pub pvi_mw: u32,
    /// Source power for `pout_mw` through the load's efficiency curve [mW]
    /// (an estimate, 0 while not running).
    pub psrc_mw: u32,
    /// Duty cycle [0.1 %].
    pub duty_permille: u16,
    /// NTC divider voltage [mV] (no conversion to temperature).
    pub temp_mv: u16,
}

impl Telemetry {
    pub const LEN: usize = 28;

    pub fn encode(&self) -> [u8; Self::LEN] {
        let mut b = [0u8; Self::LEN];
        b[0] = VERSION;
        b[1] = self.seq;
        b[2] = self.state as u8;
        b[3] = self.fault as u8;
        b[4..6].copy_from_slice(&self.vin_mv.to_le_bytes());
        b[6..8].copy_from_slice(&self.vout_mv.to_le_bytes());
        b[8..10].copy_from_slice(&self.iout_ma.to_le_bytes());
        b[10..14].copy_from_slice(&self.pout_mw.to_le_bytes());
        b[14..18].copy_from_slice(&self.pvi_mw.to_le_bytes());
        b[18..20].copy_from_slice(&self.duty_permille.to_le_bytes());
        b[20..22].copy_from_slice(&self.temp_mv.to_le_bytes());
        b[22] = (self.stages & 0x3) | ((self.ballast as u8 & 0x3) << 4);
        b[23..27].copy_from_slice(&self.psrc_mw.to_le_bytes());
        b[27] = crc8(&b[..27]);
        b
    }

    pub fn decode(b: &[u8]) -> Result<Self, FrameError> {
        if b.len() != Self::LEN {
            return Err(FrameError::Length);
        }
        if crc8(&b[..27]) != b[27] {
            return Err(FrameError::Crc);
        }
        if b[0] != VERSION {
            return Err(FrameError::Version);
        }
        let u16_at = |i: usize| u16::from_le_bytes([b[i], b[i + 1]]);
        let u32_at = |i: usize| u32::from_le_bytes([b[i], b[i + 1], b[i + 2], b[i + 3]]);
        Ok(Self {
            seq: b[1],
            state: State::from_u8(b[2]),
            fault: Fault::from_u8(b[3]),
            ballast: Ballast::from_u8((b[22] >> 4) & 0x3).ok_or(FrameError::Field)?,
            stages: b[22] & 0x3,
            vin_mv: u16_at(4),
            vout_mv: u16_at(6),
            iout_ma: i16::from_le_bytes([b[8], b[9]]),
            pout_mw: u32_at(10),
            pvi_mw: u32_at(14),
            duty_permille: u16_at(18),
            temp_mv: u16_at(20),
            psrc_mw: u32_at(23),
        })
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn crc8_smbus_check_value() {
        // CRC-8/SMBUS check value for "123456789".
        assert_eq!(crc8(b"123456789"), 0xF4);
    }

    #[test]
    fn command_round_trip() {
        let c = Command { seq: 7, arm: true, clear_fault: false, ballast: Ballast::R1, max_stages: 2,
                          p_mw: 70_000, p_at_source: true, limit_ma: 2100, contract_mv: 28000, vin_min_mv: 25000 };
        assert_eq!(Command::decode(&c.encode()), Ok(c));
    }

    #[test]
    fn telemetry_round_trip() {
        let t = Telemetry { seq: 9, state: State::Running, fault: Fault::BallastMismatch, ballast: Ballast::R1,
                            stages: 3, vin_mv: 27950, vout_mv: 8360, iout_ma: 8310, pout_mw: 69_890,
                            pvi_mw: 69_470, psrc_mw: 84_100, duty_permille: 303, temp_mv: 1650 };
        assert_eq!(Telemetry::decode(&t.encode()), Ok(t));
    }

    #[test]
    fn corrupt_frames_are_rejected() {
        let mut b = Command::default().encode();
        b[4] ^= 1;
        assert_eq!(Command::decode(&b), Err(FrameError::Crc));
        assert_eq!(Telemetry::decode(&[0u8; 5]), Err(FrameError::Length));
        let mut t = Telemetry::default().encode();
        t[0] = 1;
        t[27] = crc8(&t[..27]);
        assert_eq!(Telemetry::decode(&t), Err(FrameError::Version));
        let mut c = Command::default().encode();
        c[2] |= 0x3 << 2; // ballast code 3
        c[13] = crc8(&c[..13]);
        assert_eq!(Command::decode(&c), Err(FrameError::Field));
    }

    #[test]
    fn ballast_codes_and_stage_clamp() {
        assert_eq!(Ballast::from_ohms(1), Some(Ballast::R1));
        assert_eq!(Ballast::from_ohms(10), Some(Ballast::R10));
        assert_eq!(Ballast::from_ohms(11), None);
        assert_eq!(Command::default().ballast, Ballast::R10);
        let mut c = Command::default();
        assert_eq!(c.stages_allowed(), 1);
        c.max_stages = 9;
        assert_eq!(c.stages_allowed(), 3);
    }
}
