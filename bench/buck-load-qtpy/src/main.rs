//! Buck converter as a power-target load (QT Py RP2040).
//!
//! The host (`bu load`, `bu bench`) commands the load over the QT Py's USB
//! CDC console (src/console.rs): every `cmd` line carries a load_link::Command
//! (arm, power target, contract limits, ballast, phase stages) and gets one
//! `TEL` telemetry line back.  The load_control law runs at 1 kHz and keeps its own limits; with
//! no command for 250 ms it faults with every driver off.  (The I2C link to
//! the PD sink was dropped 2026-10-06: this QT Py's STEMMA pads cannot drive
//! low, so it could never ACK.)  Pin map, scales and the gate-driver hazard:
//! src/board.rs.
#![no_std]
#![no_main]

mod board;
mod console;

use core::cell::RefCell;

use embassy_executor::Spawner;
use embassy_rp::adc::{self, Adc, Channel};
use embassy_rp::gpio::{Level, Output, Pull};
use embassy_rp::peripherals::USB;
use embassy_rp::{bind_interrupts, usb};
use embassy_sync::blocking_mutex::Mutex;
use embassy_sync::blocking_mutex::raw::CriticalSectionRawMutex;
use embassy_time::{Duration, Instant, Ticker};
use load_control::{Controller, Measurement, Presets};
use load_link::{Command, Telemetry};

bind_interrupts!(struct Irqs {
    ADC_IRQ_FIFO => adc::InterruptHandler;
    USBCTRL_IRQ => usb::InterruptHandler<USB>;
});

/// Raw readings and link counters for the USB console and the BOOTSEL gate.
#[derive(Clone, Copy, Default)]
pub struct Diag {
    /// At least one control period has run (telemetry is real).
    pub valid: bool,
    /// ADC averages [counts]: GPIO26, GPIO27, GPIO28, GPIO29.
    pub raw26: f32,
    pub raw27: f32,
    pub raw28: f32,
    pub raw29: f32,
    /// Current-sense zero [counts], tracked while the drivers are disabled.
    pub izero: f32,
    /// A phase's driver is enabled.
    pub enable: bool,
    /// Host commands accepted / rejected (unparsable).
    pub frames: u32,
    pub bad_frames: u32,
    /// The last 8 control periods before the latest fault, oldest first:
    /// (iout_ma, raw GPIO28 - zero [counts], stages that switched, vout_mv).
    pub trip: [(i32, f32, u8, u32); 8],
}

pub struct Shared {
    pub cmd: Option<Command>,
    pub cmd_at: Instant,
    pub telemetry: Telemetry,
    pub diag: Diag,
}

pub static SHARED: Mutex<CriticalSectionRawMutex, RefCell<Shared>> = Mutex::new(RefCell::new(Shared {
    cmd: None,
    cmd_at: Instant::from_ticks(0),
    telemetry: Telemetry {
        seq: 0,
        state: load_link::State::Off,
        fault: load_link::Fault::None,
        ballast: load_link::Ballast::R10,
        stages: 0,
        vin_mv: 0,
        vout_mv: 0,
        iout_ma: 0,
        pout_mw: 0,
        pvi_mw: 0,
        psrc_mw: 0,
        duty_permille: 0,
        temp_mv: 0,
    },
    diag: Diag {
        valid: false,
        raw26: 0.0,
        raw27: 0.0,
        raw28: 0.0,
        raw29: 0.0,
        izero: 0.0,
        enable: false,
        frames: 0,
        bad_frames: 0,
        trip: [(0, 0.0, 0, 0); 8],
    },
}));

/// The RP2040 may reset (BOOTSEL, reflash) only while the low-side FETs it
/// would turn on can do no harm: driver off, the higher tap under 4.5 V (no
/// gate rail) and the lower one under 0.3 V (+OUT discharged).  Taken as
/// higher/lower so it holds whichever tap is VIN (board.rs).  +OUT's fitted
/// zero (board.rs) reads about 0.2 V low near 0 V, so its limit is a reading
/// of 0.1 V: raw 33.5 counts, 0.30 V at the 2026-12-07 scale.
pub fn bootsel_allowed(s: &Shared) -> Result<(), &'static str> {
    let (a, b) = (s.telemetry.vin_mv, s.telemetry.vout_mv);
    let (lo, hi) = if a < b { (a, b) } else { (b, a) };
    if !s.diag.valid {
        Err("no measurement yet")
    } else if s.diag.enable {
        Err("load running")
    } else if hi > 4500 {
        Err("a tap is above 4.5 V: the gate rail may be live")
    } else if lo > 100 {
        Err("both taps above 0.3 V: +OUT may be charged")
    } else {
        Ok(())
    }
}

#[embassy_executor::main]
async fn main(spawner: Spawner) {
    let p = embassy_rp::init(Default::default());

    // Every driver off before anything else: a floating DISABLE enables the
    // driver, and a low PWM then turns its low side on (board.rs).
    let disable2 = Output::new(p.PIN_3, Level::High);
    let disable13 = Output::new(p.PIN_5, Level::High);
    let fan = Output::new(p.PIN_20, Level::Low);

    // Phases 1 and 3 (one pin pair, board.rs) switch only in the
    // multi-phase build; otherwise they stay parked for the life of the
    // program.
    #[cfg(feature = "multi-phase")]
    let stage = power::Stage::new(p.PWM_SLICE3, p.PIN_6, p.PWM_SLICE2, p.PIN_4, disable2, disable13, fan);
    #[cfg(all(feature = "power-stage", not(feature = "multi-phase")))]
    let stage = {
        core::mem::forget((disable13, Output::new(p.PIN_4, Level::Low)));
        power::Stage::new(p.PWM_SLICE3, p.PIN_6, disable2, fan)
    };
    #[cfg(not(feature = "power-stage"))]
    let stage = {
        core::mem::forget((disable13, Output::new(p.PIN_4, Level::Low)));
        power::Stage::new(Output::new(p.PIN_6, Level::Low), disable2, fan)
    };

    let adc = Adc::new(p.ADC, Irqs, adc::Config::default());
    let sense = Sense {
        adc,
        vin: Channel::new_pin(p.PIN_26, Pull::None),
        vout: Channel::new_pin(p.PIN_27, Pull::None),
        iout: Channel::new_pin(p.PIN_28, Pull::None),
        temp: Channel::new_pin(p.PIN_29, Pull::None),
    };
    spawner.spawn(control_task(sense, stage).unwrap());

    console::start(spawner, usb::Driver::new(p.USB, Irqs));
}

/// Stores a command from the host (console `cmd`); the control task picks it
/// up on its next 1 ms period and judges its age against the watchdog.
pub fn accept_command(cmd: Command) {
    SHARED.lock(|s| {
        let mut s = s.borrow_mut();
        s.cmd = Some(cmd);
        s.cmd_at = Instant::now();
        s.diag.frames = s.diag.frames.wrapping_add(1);
    });
}

struct Sense {
    adc: Adc<'static, adc::Async>,
    vin: Channel<'static>,
    vout: Channel<'static>,
    iout: Channel<'static>,
    temp: Channel<'static>,
}

/// Average of `n` conversions (~2 us each at the 48 MHz ADC clock) [counts].
async fn avg(adc: &mut Adc<'static, adc::Async>, ch: &mut Channel<'static>, n: u32) -> f32 {
    let mut sum = 0u32;
    for _ in 0..n {
        sum += adc.read(ch).await.unwrap_or(0) as u32;
    }
    sum as f32 / n as f32
}

#[embassy_executor::task]
async fn control_task(mut sense: Sense, mut stage: power::Stage) -> ! {
    let mut ctrl = Controller::new(Presets::BENCH, power::PRESENT);
    let mut ticker = Ticker::every(Duration::from_millis(1));
    let mut temp_raw = 0.0f32;
    let mut izero: Option<f32> = None;
    let mut off_ms: u32 = 0;
    // Stages that switched while this period's current was sampled.
    let mut run_stages: u8 = 0;
    // Recent periods for the fault snapshot (Diag::trip).
    let mut hist = [(0i32, 0f32, 0u8, 0u32); 8];
    let mut was_fault = false;
    let mut tick: u32 = 0;
    loop {
        ticker.next().await;
        tick = tick.wrapping_add(1);
        let vin = avg(&mut sense.adc, &mut sense.vin, 4).await;
        let vout = avg(&mut sense.adc, &mut sense.vout, 4).await;
        // 16 samples: one phase of 1 uH at 438 kHz ripples by amps, and the
        // samples are not synchronised to the PWM.
        let iout = avg(&mut sense.adc, &mut sense.iout, 16).await;
        if tick % 100 == 0 || tick == 1 {
            temp_raw = avg(&mut sense.adc, &mut sense.temp, 4).await;
        }

        // Current zero: with the driver disabled no current can flow, so
        // track the amplifier's offset then and hold it while running.
        off_ms = if stage.enabled() { 0 } else { off_ms.saturating_add(1) };
        let zero = match izero {
            None => iout,
            Some(z) if off_ms > 50 => z + (iout - z) * 0.01,
            Some(z) => z,
        };
        izero = Some(zero);

        let m = Measurement {
            vin_mv: board::vin_mv(vin),
            vout_mv: board::vout_mv(vout),
            iout_ma: board::amps_ma(iout, zero, run_stages),
        };

        let (cmd, age_ms) = SHARED.lock(|s| {
            let s = s.borrow();
            (s.cmd, Instant::now().saturating_duration_since(s.cmd_at).as_millis() as u32)
        });
        // The host may ask for more stages than this build switches.
        let cmd = cmd.map(|mut c| {
            c.max_stages = c.stages_allowed().min(power::MAX_STAGES);
            c
        });
        hist.rotate_left(1);
        hist[7] = (m.iout_ma, iout - zero, run_stages, m.vout_mv);
        let out = ctrl.step(m, cmd.map(|c| (c, age_ms)), 1);
        stage.apply(out.stages, out.duty_permille);
        run_stages = out.stages;
        let new_fault = out.state == load_link::State::Fault && !was_fault;
        was_fault = out.state == load_link::State::Fault;

        SHARED.lock(|s| {
            let mut s = s.borrow_mut();
            s.telemetry = Telemetry {
                seq: cmd.map_or(0, |c| c.seq),
                state: out.state,
                fault: out.fault,
                ballast: out.ballast,
                stages: out.stages,
                vin_mv: m.vin_mv.min(u16::MAX as u32) as u16,
                vout_mv: m.vout_mv.min(u16::MAX as u32) as u16,
                iout_ma: m.iout_ma.clamp(i16::MIN as i32, i16::MAX as i32) as i16,
                pout_mw: out.pout_mw,
                pvi_mw: out.pvi_mw,
                psrc_mw: out.psrc_mw,
                duty_permille: out.duty_permille,
                temp_mv: board::pin_mv(temp_raw) as u16,
            };
            let d = &mut s.diag;
            d.valid = true;
            d.raw26 = vin;
            d.raw27 = vout;
            d.raw28 = iout;
            d.raw29 = temp_raw;
            d.izero = zero;
            d.enable = stage.enabled();
            if new_fault {
                d.trip = hist;
            }
        });
    }
}

#[cfg(not(feature = "power-stage"))]
mod power {
    use embassy_rp::gpio::Output;

    /// Telemetry-only build: every phase stays parked.
    pub const PRESENT: bool = false;
    pub const MAX_STAGES: u8 = 1;

    pub struct Stage {
        _pwm: Output<'static>,
        _disable: Output<'static>,
        _fan: Output<'static>,
    }

    impl Stage {
        pub fn new(pwm: Output<'static>, disable: Output<'static>, fan: Output<'static>) -> Self {
            Self { _pwm: pwm, _disable: disable, _fan: fan }
        }

        pub fn apply(&mut self, _stages: u8, _duty_permille: u16) {}

        pub fn enabled(&self) -> bool {
            false
        }
    }
}

#[cfg(all(feature = "power-stage", not(feature = "multi-phase")))]
mod power {
    use embassy_rp::Peri;
    use embassy_rp::gpio::Output;
    use embassy_rp::peripherals::{PIN_6, PWM_SLICE3};
    use embassy_rp::pwm::{Config, Pwm};

    use crate::board;

    pub const PRESENT: bool = true;
    /// Phase 2 only: the pair (phases 1+3) needs the multi-phase build.
    pub const MAX_STAGES: u8 = 1;

    /// Phase 2 only: PWM on GPIO6 (slice 3 A), DISABLE on GPIO3.
    pub struct Stage {
        pwm: Pwm<'static>,
        cfg: Config,
        disable: Output<'static>,
        fan: Output<'static>,
        on: bool,
        dither: f32,
    }

    impl Stage {
        /// `disable` must already be high (main parks it first).
        pub fn new(
            slice: Peri<'static, PWM_SLICE3>,
            pin: Peri<'static, PIN_6>,
            disable: Output<'static>,
            fan: Output<'static>,
        ) -> Self {
            let mut cfg = Config::default();
            cfg.top = board::PWM_TOP;
            cfg.compare_a = 0;
            let pwm = Pwm::new_output_a(slice, pin, cfg.clone());
            Self { pwm, cfg, disable, fan, on: false, dither: 0.0 }
        }

        /// `stages` 0 = off; any other value runs phase 2 (the control law
        /// never asks for more than MAX_STAGES).
        pub fn apply(&mut self, stages: u8, duty_permille: u16) {
            if stages > 0 {
                self.cfg.compare_a = board::compare_dithered(duty_permille, &mut self.dither);
                self.pwm.set_config(&self.cfg);
                if !self.on {
                    super::latch(&mut self.pwm);
                }
                self.disable.set_low();
                self.fan.set_high();
            } else {
                // Both FETs off first, then park the PWM.
                self.disable.set_high();
                self.cfg.compare_a = 0;
                self.pwm.set_config(&self.cfg);
                self.fan.set_low();
                self.dither = 0.0;
            }
            self.on = stages > 0;
        }

        pub fn enabled(&self) -> bool {
            self.on
        }
    }
}

#[cfg(feature = "multi-phase")]
mod power {
    use embassy_rp::Peri;
    use embassy_rp::gpio::Output;
    use embassy_rp::peripherals::{PIN_4, PIN_6, PWM_SLICE2, PWM_SLICE3};
    use embassy_rp::pwm::{Config, Pwm, PwmBatch};

    use crate::board;

    pub const PRESENT: bool = true;
    pub const MAX_STAGES: u8 = load_link::MAX_STAGES;

    /// Phase 2 (PWM GPIO6 = slice 3 A, DISABLE GPIO3) and the pair, phases
    /// 1+3 (PWM GPIO4 = slice 2 A, DISABLE GPIO5).  Stage 1 = phase 2,
    /// stage 2 = the pair, stage 3 = both (board.rs).  The pair's counter runs
    /// half a period behind phase 2's, so in stage 3 the input ripple of the
    /// two groups partly cancels.
    pub struct Stage {
        pwm2: Pwm<'static>,
        pwm13: Pwm<'static>,
        cfg: Config,
        disable2: Output<'static>,
        disable13: Output<'static>,
        fan: Output<'static>,
        stages: u8,
        dither: f32,
    }

    /// (phase 2 on, pair on) for a stage count.
    fn groups(stages: u8) -> (bool, bool) {
        match stages {
            0 => (false, false),
            1 => (true, false),
            2 => (false, true),
            _ => (true, true),
        }
    }

    impl Stage {
        /// Both DISABLE lines must already be high (main parks them first).
        pub fn new(
            slice2: Peri<'static, PWM_SLICE3>,
            pin2: Peri<'static, PIN_6>,
            slice13: Peri<'static, PWM_SLICE2>,
            pin13: Peri<'static, PIN_4>,
            disable2: Output<'static>,
            disable13: Output<'static>,
            fan: Output<'static>,
        ) -> Self {
            let mut cfg = Config::default();
            cfg.top = board::PWM_TOP;
            cfg.compare_a = 0;
            // Configure both stopped, offset the counters, start them together.
            cfg.enable = false;
            let pwm2 = Pwm::new_output_a(slice2, pin2, cfg.clone());
            let pwm13 = Pwm::new_output_a(slice13, pin13, cfg.clone());
            pwm2.set_counter(0);
            pwm13.set_counter((board::PWM_TOP + 1) / 2);
            PwmBatch::set_enabled(true, |b| {
                b.enable(&pwm2);
                b.enable(&pwm13);
            });
            // Later set_config calls must keep the slices running.
            cfg.enable = true;
            Self { pwm2, pwm13, cfg, disable2, disable13, fan, stages: 0, dither: 0.0 }
        }

        pub fn apply(&mut self, stages: u8, duty_permille: u16) {
            let (on2, on13) = groups(stages);
            // Drivers leaving first, so a hand-over never overlaps at the old compare.
            if !on2 {
                self.disable2.set_high();
            }
            if !on13 {
                self.disable13.set_high();
            }
            let cmp = if stages > 0 { board::compare_dithered(duty_permille, &mut self.dither) } else { 0 };
            self.cfg.compare_a = if on2 { cmp } else { 0 };
            self.pwm2.set_config(&self.cfg);
            self.cfg.compare_a = if on13 { cmp } else { 0 };
            self.pwm13.set_config(&self.cfg);
            let (was2, was13) = groups(self.stages);
            if on2 {
                if !was2 {
                    super::latch(&mut self.pwm2);
                }
                self.disable2.set_low();
            }
            if on13 {
                if !was13 {
                    super::latch(&mut self.pwm13);
                }
                self.disable13.set_low();
            }
            if stages > 0 {
                self.fan.set_high();
            } else {
                self.fan.set_low();
                self.dither = 0.0;
            }
            self.stages = stages;
        }

        pub fn enabled(&self) -> bool {
            self.stages > 0
        }
    }
}

/// Waits until a slice wraps (at most one 2.3 us period), so a compare just
/// written is in force.  CC is double-buffered: a driver enabled before the
/// wrap would run up to one period at the parked compare of 0, low side on
/// for the whole period, which drives the inductor current to about
/// -V_out · 2.3 us / 1 uH (-18 A from 8 V).
#[cfg(feature = "power-stage")]
fn latch(pwm: &mut embassy_rp::pwm::Pwm<'static>) {
    pwm.clear_wrapped();
    while !pwm.wrapped() {}
}

/// Drivers off without trusting any HAL state: the three DISABLE pins to SIO,
/// driven high, then halt.  A hung loop with the PWM running would otherwise
/// keep switching open loop.
#[panic_handler]
fn panic(_info: &core::panic::PanicInfo) -> ! {
    cortex_m::interrupt::disable();
    const IO_BANK0_GPIO0_CTRL: usize = 0x4001_4004;
    const SIO_GPIO_OUT_SET: usize = 0xd000_0014;
    const SIO_GPIO_OE_SET: usize = 0xd000_0024;
    const FUNCSEL_SIO: u32 = 5;
    // SAFETY: fixed RP2040 register addresses; nothing else runs after this.
    unsafe {
        core::ptr::write_volatile(SIO_GPIO_OUT_SET as *mut u32, board::DISABLE_MASK);
        core::ptr::write_volatile(SIO_GPIO_OE_SET as *mut u32, board::DISABLE_MASK);
        for gpio in board::DISABLE_GPIOS {
            core::ptr::write_volatile((IO_BANK0_GPIO0_CTRL + 8 * gpio) as *mut u32, FUNCSEL_SIO);
        }
    }
    loop {
        cortex_m::asm::nop();
    }
}
