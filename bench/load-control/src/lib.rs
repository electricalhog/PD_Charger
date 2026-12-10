//! Power-target control law for the buck load, independent of hardware so it
//! runs under `cargo test` on the host.
//!
//! The load is a synchronous buck into a ballast resistor R, so output power
//! is set through the output voltage: V* = sqrt(P* · R).  The buck's current
//! sense (total output current, scaled for tens of amps) trips over-current,
//! checks that the resistor is the one selected, and stages the phases; power
//! is computed from V_out.
//!
//! Two ballasts ([`Presets`]): the original 10 Ω / 10 W and, from 2026-12-07,
//! 1 Ω / 100 W.  The host picks one with each command; the load takes it when
//! it arms.  Neither preset can overload the other resistor: the 10 Ω preset
//! trips at 1.5 A (2.3 W into 1 Ω), and the 1 Ω preset on the 10 Ω draws a
//! tenth of the current it expects, which trips `BallastMismatch` within
//! 50 ms of V_out passing 1 V.
//!
//! Phases are staged as the buck's own firmware did (`_20v_Buck_Converter.c`
//! `write_pwm`): phase 2 alone, then phases 1+3 (the pin pair on GPIO4/5),
//! then all three, with hysteresis on the current the setpoint implies.  The
//! host caps the stage count; the default (1) keeps phase 2 alone, as before.
//!
//! Every call to [`Controller::step`] gets fresh measurements, the latest
//! command and its age, and returns the duty cycle and which phases may
//! switch.  Anything that is not `Running` returns `stages = 0`, which the
//! board maps to all DISABLE lines high (both FETs off): stopping by "0 %
//! duty" would leave the low side switching and pull the output capacitor's
//! energy back into VBUS.
#![no_std]

use load_link::{Ballast, Command, Fault, MAX_STAGES, State};

#[derive(Clone, Copy, Debug)]
pub struct Params {
    /// Ballast resistance [mΩ].
    pub r_ballast_mohm: u32,
    /// Power the ballast may take [mW] (derated from its rating).
    pub p_ballast_max_mw: u32,
    /// Output over-voltage trip above the ballast's voltage limit [mV].
    pub vout_trip_margin_mv: u32,
    /// Output over-current trip for this ballast [mA] (the active stage's
    /// trip in [`Stages`] applies too).
    pub iout_trip_ma: i32,
    /// Efficiency from the source (the charger's output) to the ballast, by
    /// output power: (P_out [mW], efficiency [per mille]), rising P_out,
    /// linear between points and flat past the ends.  It includes the cable
    /// and contacts from the charger to the load.  [`Params::eta`].
    pub eta_curve: &'static [(u32, u16)],
    /// Share of the contract's power (contract_mv · limit_ma) the load plans
    /// to draw through the efficiency curve [per mille]: headroom under the
    /// source's current limit for the curve's error and the control ripple.
    pub contract_use_permille: u32,
    /// Maximum duty cycle [0.1 %].
    pub duty_max_permille: u32,
    /// Setpoint slew up / down [mV per ms].  Down must stay slower than the
    /// R·C_out discharge so the buck never runs backwards into VBUS.
    pub slew_up_mv_per_ms: f32,
    pub slew_down_mv_per_ms: f32,
    /// Integral gain [0.1 % duty per (mV · ms)].
    pub ki: f32,
    /// Integral clamp [0.1 % duty].
    pub integ_limit_permille: f32,
    /// V_in below this while armed means VBUS went away (Hard Reset, detach).
    pub vbus_lost_mv: u32,
    /// How long V_in may sit under Command::vin_min_mv before faulting [ms].
    pub vin_sag_ms: u32,
    /// How long the input-current estimate may exceed the limit by 15 % [ms].
    pub input_oc_ms: u32,
    /// Command age after which a running load faults [ms].
    pub watchdog_ms: u32,
    /// Ballast check: once V_out / R is at least this [mA] (and V_out ≥ 1 V),
    /// the measured current must be within a factor 2 of it ...
    pub check_min_ma: u32,
    /// ... or the load faults after this long [ms].
    pub check_ms: u32,
}

impl Params {
    /// 10 Ω / 10 W ballast, derated to 7 W.
    pub const BENCH_10R_10W: Params = Params {
        r_ballast_mohm: 10_000,
        p_ballast_max_mw: 7_000,
        vout_trip_margin_mv: 1_500,
        iout_trip_ma: 1_500,
        // Not measured for the 10 Ω: the 0.8 assumed until 2026-12-08.
        eta_curve: &[(0, 800)],
        contract_use_permille: 1000,
        duty_max_permille: 900,
        slew_up_mv_per_ms: 5.0,
        slew_down_mv_per_ms: 2.0,
        ki: 0.0005,
        integ_limit_permille: 100.0,
        vbus_lost_mv: 4_000,
        vin_sag_ms: 5,
        input_oc_ms: 20,
        watchdog_ms: load_link::WATCHDOG_MS as u32,
        // V_out / 10 Ω reaches 1 A only above the 8.4 V limit: no check.
        check_min_ma: 1_000,
        check_ms: 50,
    };

    /// The 10 Ω / 10 W ballast overloaded to 25 W for short bench runs (Dan, 2026-10-19:
    /// 5 s at 25 W next to the 25.3 Ω for 56 W at 28 V).  2.5x the resistor's rating:
    /// arm it only for runs of a few seconds.  Faster setpoint rise so the 15.8 V
    /// target is reached in about 0.8 s.
    pub const BENCH_10R_OVERLOAD_25W: Params = Params {
        p_ballast_max_mw: 25_000,
        iout_trip_ma: 2_000,
        slew_up_mv_per_ms: 20.0,
        ..Params::BENCH_10R_10W
    };

    /// 1 Ω / 100 W ballast (2026-12-07) on a large heat sink with good
    /// convection: the user rates it for 140 W peak at an 8-in-10-minute duty
    /// (2026-12-08); the duty is the host's job.  140 W is 11.83 V, 11.8 A
    /// (stage 3).  The over-voltage trip is 12.62 V (157 W), the current trip
    /// 14 A.  R·C_out is 8.4 ms, far faster than the 2 V/s step-down.
    ///
    /// Measured 2026-12-08 (bench/results/2026-12-08/load-cal): 1.0155 Ω hot
    /// (scope on its terminals against the user's ammeter in its loop, 9-10.4 A;
    /// 1.009 Ω at 70 W), and the efficiency from the charger's output (its own
    /// V_out · I_out) to the resistor (CH1² / 1.0155 Ω), 28 V contract, 20 s
    /// steps.  At 28 V / 5 A the contract caps P_out at about 114 W (137 W from
    /// the charger, 4.9 A).
    pub const BENCH_1R_100W: Params = Params {
        r_ballast_mohm: 1_015,
        eta_curve: &[
            (6_900, 554),
            (13_500, 679),
            (18_500, 746),
            (29_000, 766),
            (48_200, 808),
            (68_000, 830),
            (83_600, 828),
            (93_000, 827),
            (102_300, 832),
            (108_700, 834),
        ],
        contract_use_permille: 980,
        p_ballast_max_mw: 140_000,
        vout_trip_margin_mv: 700,
        iout_trip_ma: 14_000,
        check_min_ma: 1_000,
        ..Params::BENCH_10R_10W
    };

    /// Efficiency from the source to the ballast at `p_out_mw` (the curve).
    pub fn eta(&self, p_out_mw: f32) -> f32 {
        let c = self.eta_curve;
        let (first, last) = (c[0], c[c.len() - 1]);
        if p_out_mw <= first.0 as f32 {
            return first.1 as f32 / 1000.0;
        }
        for w in c.windows(2) {
            let ((p0, e0), (p1, e1)) = (w[0], w[1]);
            if p_out_mw <= p1 as f32 {
                let t = (p_out_mw - p0 as f32) / (p1 - p0) as f32;
                return (e0 as f32 + t * (e1 as f32 - e0 as f32)) / 1000.0;
            }
        }
        last.1 as f32 / 1000.0
    }

    /// The output power the source's `p_src_mw` gives through the curve:
    /// P_out = eta(P_out) · P_src (fixed point, a few iterations).
    pub fn p_out_for_source(&self, p_src_mw: f32) -> f32 {
        let mut p = p_src_mw * self.eta(p_src_mw);
        for _ in 0..4 {
            p = p_src_mw * self.eta(p);
        }
        p
    }

    /// Highest V_out the ballast allows: sqrt(P_max · R) [mV].
    pub fn vout_max_mv(&self) -> f32 {
        libm::sqrtf(self.p_ballast_max_mw as f32 * self.r_ballast_mohm as f32)
    }
}

/// Phase staging of the three-phase buck, on the output current the setpoint
/// implies (V_cmd / R).  Index 0 = stage 1 (phase 2 alone), 1 = stage 2
/// (phases 1+3), 2 = stage 3 (all three).
#[derive(Clone, Copy, Debug)]
pub struct Stages {
    /// Go up from stage n+1 above `up_ma[n]` ...
    pub up_ma: [u32; 2],
    /// ... and back down below `down_ma[n]`.
    pub down_ma: [u32; 2],
    /// Most output current with at most n+1 stages allowed [mA]; caps the power.
    pub imax_ma: [u32; 3],
    /// Output over-current trip while n+1 stages switch [mA].
    pub trip_ma: [i32; 3],
}

impl Stages {
    /// The buck firmware staged at 5 and 10 A of measured current, no
    /// hysteresis; 4.5 / 9 A up and 3.5 / 8 A down here, 4.5 A per phase.
    pub const BUCK: Stages = Stages {
        up_ma: [4_500, 9_000],
        down_ma: [3_500, 8_000],
        imax_ma: [4_500, 9_000, 13_500],
        trip_ma: [6_000, 11_000, 15_000],
    };
}

/// The ballasts the load knows and the phase staging.
#[derive(Clone, Copy, Debug)]
pub struct Presets {
    pub r10: Params,
    pub r1: Params,
    pub stages: Stages,
}

impl Presets {
    pub const BENCH: Presets = Presets { r10: Params::BENCH_10R_10W, r1: Params::BENCH_1R_100W, stages: Stages::BUCK };

    pub fn params(&self, b: Ballast) -> &Params {
        match b {
            Ballast::R10 => &self.r10,
            Ballast::R1 => &self.r1,
        }
    }
}

#[derive(Clone, Copy, Debug, Default)]
pub struct Measurement {
    pub vin_mv: u32,
    pub vout_mv: u32,
    pub iout_ma: i32,
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Output {
    pub state: State,
    pub fault: Fault,
    /// The ballast whose limits apply.
    pub ballast: Ballast,
    /// Phase stages that may switch: 0 = every DISABLE high, 1 = phase 2,
    /// 2 = phases 1+3, 3 = all three.
    pub stages: u8,
    pub duty_permille: u16,
    /// V_out^2 / R [mW].
    pub pout_mw: u32,
    /// V_out · I_out [mW] (0 for a negative current reading).
    pub pvi_mw: u32,
    /// Source power the efficiency curve gives for `pout_mw` [mW] (0 while
    /// not running).
    pub psrc_mw: u32,
}

impl Output {
    /// Gate drivers may switch.
    pub fn enable(&self) -> bool {
        self.stages > 0
    }
}

pub struct Controller {
    presets: Presets,
    ballast: Ballast,
    state: State,
    fault: Fault,
    v_cmd_mv: f32,
    integ: f32,
    sag_ms: u32,
    oc_ms: u32,
    check_ms: u32,
    stages: u8,
}

impl Controller {
    /// `power_stage` false: telemetry only, never arms (NoPowerStage).
    pub fn new(presets: Presets, power_stage: bool) -> Self {
        Self {
            presets,
            ballast: Ballast::R10,
            state: if power_stage { State::Off } else { State::NoPowerStage },
            fault: Fault::None,
            v_cmd_mv: 0.0,
            integ: 0.0,
            sag_ms: 0,
            oc_ms: 0,
            check_ms: 0,
            stages: 0,
        }
    }

    /// Limits of the ballast in force.
    pub fn params(&self) -> &Params {
        self.presets.params(self.ballast)
    }

    fn trip(&mut self, fault: Fault) {
        self.state = State::Fault;
        self.fault = fault;
    }

    /// One control period.  `cmd` is the latest valid command and its age in
    /// ms (None if none ever arrived).
    pub fn step(&mut self, m: Measurement, cmd: Option<(Command, u32)>, dt_ms: u32) -> Output {
        let fresh = cmd.filter(|(_, age)| *age <= self.params().watchdog_ms).map(|(c, _)| c);

        match self.state {
            State::NoPowerStage => {}
            State::Fault => {
                if let Some(c) = fresh
                    && c.clear_fault
                    && !c.arm
                {
                    self.state = State::Off;
                    self.fault = Fault::None;
                }
            }
            State::Off => {
                if let Some(c) = fresh {
                    // Report (and later arm with) the ballast the host names.
                    self.ballast = c.ballast;
                    if c.arm && c.limit_ma > 0 && m.vin_mv >= self.params().vbus_lost_mv && m.vin_mv >= c.vin_min_mv as u32
                    {
                        // Bumpless: start from whatever the output capacitor holds.
                        self.v_cmd_mv = m.vout_mv as f32;
                        self.integ = 0.0;
                        self.sag_ms = 0;
                        self.oc_ms = 0;
                        self.check_ms = 0;
                        self.stages = 1;
                        self.state = State::Running;
                    }
                }
            }
            State::Running => match fresh {
                None => self.trip(Fault::Watchdog),
                Some(c) if !c.arm => self.state = State::Off,
                // A different resistor needs other limits: stop, re-arm next period.
                Some(c) if c.ballast != self.ballast => self.state = State::Off,
                Some(c) => self.run(m, c, dt_ms),
            },
        }

        let p = *self.params();
        let pout_mw = (m.vout_mv as u64 * m.vout_mv as u64 / p.r_ballast_mohm as u64) as u32;
        let pvi_mw = (m.vout_mv as u64 * m.iout_ma.max(0) as u64 / 1000) as u32;
        let mut out = Output { state: self.state, fault: self.fault, ballast: self.ballast, pout_mw, pvi_mw, ..Default::default() };
        if self.state == State::Running && pout_mw > 0 {
            out.psrc_mw = (pout_mw as f32 / p.eta(pout_mw as f32)) as u32;
        }
        if self.state != State::Running {
            self.integ = 0.0;
            self.stages = 0;
            return out;
        }
        let duty = if m.vin_mv == 0 {
            0.0
        } else {
            self.v_cmd_mv * 1000.0 / m.vin_mv as f32 + self.integ
        };
        out.duty_permille = duty.clamp(0.0, p.duty_max_permille as f32) as u16;
        out.stages = self.stages;
        out
    }

    fn run(&mut self, m: Measurement, c: Command, dt_ms: u32) {
        let p = *self.params();
        let st = self.presets.stages;
        if m.vin_mv < p.vbus_lost_mv {
            return self.trip(Fault::VbusLost);
        }
        self.sag_ms = if m.vin_mv < c.vin_min_mv as u32 { self.sag_ms + dt_ms } else { 0 };
        if self.sag_ms > p.vin_sag_ms {
            return self.trip(Fault::VinSag);
        }
        let stage_idx = (self.stages.clamp(1, MAX_STAGES) - 1) as usize;
        if m.iout_ma > p.iout_trip_ma.min(st.trip_ma[stage_idx]) {
            return self.trip(Fault::OutputOverCurrent);
        }
        if m.vout_mv as f32 > p.vout_max_mv() + p.vout_trip_margin_mv as f32 {
            return self.trip(Fault::OutputOverVoltage);
        }
        // The resistor is the one selected: I_out ≈ V_out / R.
        let i_expect_ma = m.vout_mv as f32 * 1000.0 / p.r_ballast_mohm as f32;
        let off = m.vout_mv >= 1000
            && i_expect_ma >= p.check_min_ma as f32
            && !(0.5 * i_expect_ma..=2.0 * i_expect_ma).contains(&(m.iout_ma as f32));
        self.check_ms = if off { self.check_ms + dt_ms } else { 0 };
        if self.check_ms > p.check_ms {
            return self.trip(Fault::BallastMismatch);
        }
        // Source current estimated from output power through the curve, at
        // the contract voltage (the source's side of the cable).
        let v_src_mv = if c.contract_mv > 0 { c.contract_mv as f32 } else { m.vin_mv as f32 };
        let pout_mw = m.vout_mv as f32 * m.vout_mv as f32 / p.r_ballast_mohm as f32;
        let iin_est_ma = pout_mw / (p.eta(pout_mw) * v_src_mv) * 1000.0;
        self.oc_ms = if iin_est_ma > c.limit_ma as f32 * 1.15 { self.oc_ms + dt_ms } else { 0 };
        if self.oc_ms > p.input_oc_ms {
            return self.trip(Fault::InputOverCurrent);
        }

        // Power the target may use: host target, ballast rating, contract, and
        // the current the allowed phase stages carry.
        let max_stages = c.stages_allowed();
        let i_cap = st.imax_ma[(max_stages - 1) as usize] as f32;
        let p_stage_mw = i_cap * i_cap * p.r_ballast_mohm as f32 / 1e6;
        let p_contract_mw =
            p.p_out_for_source(v_src_mv * c.limit_ma as f32 / 1000.0 * p.contract_use_permille as f32 / 1000.0);
        // The host's target is at the ballast, or at the source (`p_at_source`).
        let p_target_mw = if c.p_at_source { p.p_out_for_source(c.p_mw as f32) } else { c.p_mw as f32 };
        let p_allowed = p_target_mw
            .min(p.p_ballast_max_mw as f32)
            .min(p_contract_mw)
            .min(p_stage_mw)
            .max(0.0);
        let v_target = libm::sqrtf(p_allowed * p.r_ballast_mohm as f32)
            .min(m.vin_mv as f32 * p.duty_max_permille as f32 / 1000.0)
            .min(p.vout_max_mv());

        let dt = dt_ms as f32;
        if v_target > self.v_cmd_mv {
            self.v_cmd_mv = (self.v_cmd_mv + p.slew_up_mv_per_ms * dt).min(v_target);
        } else {
            self.v_cmd_mv = (self.v_cmd_mv - p.slew_down_mv_per_ms * dt).max(v_target);
        }
        self.integ = (self.integ + p.ki * (self.v_cmd_mv - m.vout_mv as f32) * dt)
            .clamp(-p.integ_limit_permille, p.integ_limit_permille);

        // Phase staging on the current the setpoint implies.
        let i_set = self.v_cmd_mv * 1000.0 / p.r_ballast_mohm as f32;
        let mut s = self.stages.clamp(1, MAX_STAGES);
        if s < max_stages && i_set > st.up_ma[(s - 1) as usize] as f32 {
            s += 1;
        } else if s > 1 && i_set < st.down_ma[(s - 2) as usize] as f32 {
            s -= 1;
        }
        self.stages = s.min(max_stages);
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    const B: Presets = Presets::BENCH;
    const P: Params = Params::BENCH_10R_10W;

    fn cmd(arm: bool, p_mw: u32) -> Command {
        Command { seq: 1, arm, clear_fault: false, ballast: Ballast::R10, max_stages: 1, p_mw, p_at_source: false, limit_ma: 500,
                  contract_mv: 9000, vin_min_mv: 8100 }
    }

    /// 1 Ω at a 28 V / 3 A contract with every stage allowed.
    fn cmd_1r(p_mw: u32, max_stages: u8) -> Command {
        Command { seq: 1, arm: true, clear_fault: false, ballast: Ballast::R1, max_stages, p_mw, p_at_source: false, limit_ma: 3000,
                  contract_mv: 28000, vin_min_mv: 25000 }
    }

    /// Ideal buck into `r_ohm` with a first-order output: V_out follows duty·V_in.
    fn sim_r(ctrl: &mut Controller, c: Command, vin: u32, ms: u32, vout: &mut f32, r_ohm: f32) -> Output {
        let mut out = Output::default();
        for _ in 0..ms {
            let m = Measurement { vin_mv: vin, vout_mv: *vout as u32, iout_ma: (*vout / r_ohm) as i32 };
            out = ctrl.step(m, Some((c, 0)), 1);
            if out.state == State::Fault {
                return out;
            }
            let target = if out.enable() { out.duty_permille as f32 / 1000.0 * vin as f32 } else { 0.0 };
            *vout += (target - *vout) * 0.05; // ~20 ms time constant
        }
        out
    }

    fn sim(ctrl: &mut Controller, c: Command, vin: u32, ms: u32, vout: &mut f32) -> Output {
        sim_r(ctrl, c, vin, ms, vout, 10.0)
    }

    #[test]
    fn telemetry_only_build_never_arms() {
        let mut c = Controller::new(B, false);
        let o = c.step(Measurement { vin_mv: 9000, ..Default::default() }, Some((cmd(true, 2000), 0)), 1);
        assert_eq!(o.state, State::NoPowerStage);
        assert!(!o.enable());
    }

    #[test]
    fn reaches_power_target_through_vout() {
        let mut c = Controller::new(B, true);
        let mut vout = 0.0;
        let o = sim(&mut c, cmd(true, 2500), 9000, 3000, &mut vout);
        assert_eq!((o.state, o.stages), (State::Running, 1));
        // sqrt(2.5 W · 10 Ω) = 5.0 V
        assert!((vout - 5000.0).abs() < 100.0, "vout {vout}");
        assert!((o.pout_mw as i32 - 2500).abs() < 120, "pout {}", o.pout_mw);
    }

    #[test]
    fn contract_current_caps_power() {
        // 9 V · 0.5 A · 0.8 = 3.6 W allowed although 6 W was asked.
        let mut c = Controller::new(B, true);
        let mut vout = 0.0;
        let o = sim(&mut c, cmd(true, 6000), 9000, 3000, &mut vout);
        assert!(o.pout_mw <= 3700 && o.pout_mw >= 3400, "pout {}", o.pout_mw);
    }

    #[test]
    fn ballast_rating_caps_power() {
        let mut c = Controller::new(B, true);
        let mut vout = 0.0;
        let mut k = cmd(true, 20_000);
        k.limit_ma = 3000;
        k.contract_mv = 20_000;
        k.vin_min_mv = 18_000;
        let o = sim(&mut c, k, 20_000, 4000, &mut vout);
        assert!(o.pout_mw <= 7_100, "pout {}", o.pout_mw);
    }

    #[test]
    fn disarm_disables_immediately_and_watchdog_latches() {
        let mut c = Controller::new(B, true);
        let mut vout = 0.0;
        sim(&mut c, cmd(true, 1000), 9000, 200, &mut vout);
        let m = Measurement { vin_mv: 9000, vout_mv: vout as u32, iout_ma: 300 };
        let o = c.step(m, Some((cmd(false, 0), 0)), 1);
        assert_eq!((o.state, o.enable()), (State::Off, false));

        sim(&mut c, cmd(true, 1000), 9000, 200, &mut vout);
        let o = c.step(m, Some((cmd(true, 1000), P.watchdog_ms + 1)), 1);
        assert_eq!((o.state, o.fault, o.enable()), (State::Fault, Fault::Watchdog, false));
        // Clearing needs clear_fault with arm low.
        let mut clr = cmd(false, 0);
        clr.clear_fault = true;
        assert_eq!(c.step(m, Some((cmd(true, 1000), 0)), 1).state, State::Fault);
        assert_eq!(c.step(m, Some((clr, 0)), 1).state, State::Off);
    }

    #[test]
    fn vin_sag_and_vbus_loss_trip() {
        let mut c = Controller::new(B, true);
        let mut vout = 0.0;
        sim(&mut c, cmd(true, 1000), 9000, 200, &mut vout);
        let o = sim(&mut c, cmd(true, 1000), 7000, 10, &mut vout); // under 8.1 V for 10 ms
        assert_eq!(o.fault, Fault::VinSag);

        let mut c = Controller::new(B, true);
        sim(&mut c, cmd(true, 1000), 9000, 200, &mut vout);
        let o = c.step(Measurement { vin_mv: 1000, vout_mv: 3000, iout_ma: 300 }, Some((cmd(true, 1000), 0)), 1);
        assert_eq!(o.fault, Fault::VbusLost);
    }

    #[test]
    fn does_not_arm_without_contract_or_with_low_vin() {
        let mut c = Controller::new(B, true);
        let mut k = cmd(true, 1000);
        k.limit_ma = 0;
        assert_eq!(c.step(Measurement { vin_mv: 9000, ..Default::default() }, Some((k, 0)), 1).state, State::Off);
        assert_eq!(c.step(Measurement { vin_mv: 7000, ..Default::default() }, Some((cmd(true, 1000), 0)), 1).state, State::Off);
    }

    #[test]
    fn step_down_is_slew_limited() {
        let mut c = Controller::new(B, true);
        let mut vout = 0.0;
        sim(&mut c, cmd(true, 3600), 9000, 3000, &mut vout); // ~6 V
        let before = c.v_cmd_mv;
        let m = Measurement { vin_mv: 9000, vout_mv: vout as u32, iout_ma: 600 };
        c.step(m, Some((cmd(true, 100), 0)), 1);
        assert!((before - c.v_cmd_mv - P.slew_down_mv_per_ms).abs() < 0.01);
    }

    #[test]
    fn vout_limits_are_8_4_v_and_11_9_v() {
        assert!((P.vout_max_mv() - 8366.6).abs() < 1.0);
        assert!((Params::BENCH_1R_100W.vout_max_mv() - 11920.6).abs() < 1.0);
    }

    #[test]
    fn one_ohm_stages_up_to_the_pair_and_reaches_30w() {
        let mut c = Controller::new(B, true);
        let mut vout = 0.0;
        let o = sim_r(&mut c, cmd_1r(30_000, 2), 28_000, 4000, &mut vout, 1.015);
        assert_eq!((o.state, o.ballast, o.stages), (State::Running, Ballast::R1, 2));
        // sqrt(30 W · 1 Ω) = 5.48 V, 5.5 A: above the 4.5 A up-threshold.
        assert!((vout - 5477.0).abs() < 100.0, "vout {vout}");
        assert!((o.pout_mw as i32 - 30_000).abs() < 1_200, "pout {}", o.pout_mw);
        assert!((o.pvi_mw as i32 - o.pout_mw as i32).abs() < 200, "pvi {} pout {}", o.pvi_mw, o.pout_mw);
    }

    #[test]
    fn one_stage_caps_one_ohm_at_20w() {
        let mut c = Controller::new(B, true);
        let mut vout = 0.0;
        let o = sim_r(&mut c, cmd_1r(30_000, 1), 28_000, 4000, &mut vout, 1.015);
        assert_eq!((o.state, o.stages), (State::Running, 1));
        // 4.5 A² · 1.015 Ω = 20.55 W
        assert!(o.pout_mw <= 20_700 && o.pout_mw >= 19_800, "pout {}", o.pout_mw);
    }

    #[test]
    fn power_above_65_w_is_commanded_and_capped_at_70() {
        let mut c = Controller::new(B, true);
        let mut vout = 0.0;
        let mut k = cmd_1r(70_000, 3);
        k.limit_ma = 5000;
        let o = sim_r(&mut c, k, 28_000, 6000, &mut vout, 1.015);
        assert_eq!((o.state, o.stages), (State::Running, 2)); // 8.4 A: under the 9 A step to three
        assert!(o.pout_mw <= 70_500 && o.pout_mw >= 68_000, "pout {}", o.pout_mw);
    }

    #[test]
    fn one_ohm_runs_three_stages_and_the_contract_caps_it() {
        let mut c = Controller::new(B, true);
        let mut vout = 0.0;
        let mut k = cmd_1r(140_000, 3);
        k.limit_ma = 5000; // a 5 A contract: 0.834 · 0.98 · 28 V · 5 A = 114.4 W
        let o = sim_r(&mut c, k, 28_000, 8000, &mut vout, 1.015);
        assert_eq!((o.state, o.stages), (State::Running, 3)); // 10.6 A
        assert!(o.pout_mw <= 114_800 && o.pout_mw >= 113_000, "pout {}", o.pout_mw);
        // ... and the source side of that is the contract's 98 %.
        assert!((o.psrc_mw as i32 - 137_200).abs() < 1_000, "psrc {}", o.psrc_mw);
        // An uncapped contract stops at the ballast's 140 W.
        let mut c = Controller::new(B, true);
        let mut vout = 0.0;
        let mut k = cmd_1r(200_000, 3);
        k.limit_ma = 8000;
        let o = sim_r(&mut c, k, 28_000, 8000, &mut vout, 1.015);
        assert_eq!((o.state, o.stages), (State::Running, 3));
        assert!(o.pout_mw <= 140_500 && o.pout_mw >= 137_000, "pout {}", o.pout_mw);
    }

    #[test]
    fn efficiency_curve_interpolates_and_holds_its_ends() {
        let p = Params::BENCH_1R_100W;
        assert!((p.eta(1_000.0) - 0.554).abs() < 1e-4);
        assert!((p.eta(200_000.0) - 0.834).abs() < 1e-4);
        assert!((p.eta(23_750.0) - 0.756).abs() < 1e-3); // halfway 18.5 -> 29 W
        // P_out = eta(P_out) · P_src
        let po = p.p_out_for_source(120_000.0);
        assert!((po - 120_000.0 * p.eta(po)).abs() < 10.0, "p_out {po}");
    }

    #[test]
    fn a_source_target_is_converted_through_the_curve() {
        let mut c = Controller::new(B, true);
        let mut vout = 0.0;
        let mut k = cmd_1r(120_000, 3);
        k.limit_ma = 5000;
        k.p_at_source = true;
        let o = sim_r(&mut c, k, 28_000, 8000, &mut vout, 1.015);
        // About 99.6 W at the ballast (eta 0.83) and 120 W at the source.
        assert!((o.pout_mw as i32 - 99_600).abs() < 1_000, "pout {}", o.pout_mw);
        assert!((o.psrc_mw as i32 - 120_000).abs() < 1_200, "psrc {}", o.psrc_mw);
    }

    #[test]
    fn stages_come_back_down_with_hysteresis() {
        let mut c = Controller::new(B, true);
        let mut vout = 0.0;
        sim_r(&mut c, cmd_1r(30_000, 2), 28_000, 4000, &mut vout, 1.015);
        // 16 W = 4.0 A: inside the 3.5..4.5 A band, stays on the pair.
        let o = sim_r(&mut c, cmd_1r(16_000, 2), 28_000, 3000, &mut vout, 1.015);
        assert_eq!(o.stages, 2);
        // 9 W = 3.0 A: back to phase 2 alone.
        let o = sim_r(&mut c, cmd_1r(9_000, 2), 28_000, 3000, &mut vout, 1.015);
        assert_eq!(o.stages, 1);
        // Lowering the cap while running drops the stages at once.
        let o = sim_r(&mut c, cmd_1r(30_000, 2), 28_000, 4000, &mut vout, 1.015);
        assert_eq!(o.stages, 2);
        let o = sim_r(&mut c, cmd_1r(30_000, 1), 28_000, 1, &mut vout, 1.015);
        assert_eq!(o.stages, 1);
    }

    #[test]
    fn one_ohm_preset_on_the_ten_ohm_resistor_faults() {
        let mut c = Controller::new(B, true);
        let mut vout = 0.0;
        let o = sim_r(&mut c, cmd_1r(10_000, 1), 28_000, 4000, &mut vout, 10.0);
        assert_eq!((o.state, o.fault), (State::Fault, Fault::BallastMismatch));
        assert!(vout < 1500.0, "caught at {vout} mV");
    }

    #[test]
    fn ten_ohm_preset_on_the_one_ohm_resistor_trips_over_current() {
        let mut c = Controller::new(B, true);
        let mut vout = 0.0;
        let mut k = cmd(true, 7_000);
        k.limit_ma = 3000;
        k.vin_min_mv = 25_000;
        let o = sim_r(&mut c, k, 28_000, 4000, &mut vout, 1.015);
        assert_eq!((o.state, o.fault), (State::Fault, Fault::OutputOverCurrent));
        assert!(vout < 1700.0, "tripped at {vout} mV");
    }

    #[test]
    fn stage_one_current_trip_is_6_a() {
        let mut c = Controller::new(B, true);
        let mut vout = 0.0;
        sim_r(&mut c, cmd_1r(9_000, 1), 28_000, 3000, &mut vout, 1.015);
        let m = Measurement { vin_mv: 28_000, vout_mv: vout as u32, iout_ma: 6_100 };
        let o = c.step(m, Some((cmd_1r(9_000, 1), 0)), 1);
        assert_eq!(o.fault, Fault::OutputOverCurrent);
    }

    #[test]
    fn changing_the_ballast_while_running_disarms_then_rearms_with_it() {
        let mut c = Controller::new(B, true);
        let mut vout = 0.0;
        sim(&mut c, cmd(true, 2000), 20_000, 500, &mut vout);
        let m = Measurement { vin_mv: 28_000, vout_mv: vout as u32, iout_ma: (vout / 10.0) as i32 };
        let o = c.step(m, Some((cmd_1r(2000, 1), 0)), 1);
        assert_eq!((o.state, o.enable(), o.ballast), (State::Off, false, Ballast::R10));
        let o = c.step(m, Some((cmd_1r(2000, 1), 0)), 1);
        assert_eq!((o.state, o.ballast, o.stages), (State::Running, Ballast::R1, 1));
    }
}
