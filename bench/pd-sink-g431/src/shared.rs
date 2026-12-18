//! State shared between the PD task and the UART command tasks.
use core::cell::RefCell;
use core::fmt::Write;

use embassy_sync::blocking_mutex::Mutex;
use embassy_sync::blocking_mutex::raw::CriticalSectionRawMutex;
use embassy_sync::channel::Channel;
use usbpd::protocol_layer::message::data::source_capabilities::SourceCapabilities;

/// One line of output to the host (without the line ending).
pub type Line = heapless::String<320>;

/// Commands from the host that need the policy engine.
#[derive(Clone, Copy)]
pub enum Cmd {
    /// Renegotiate to the current target (`req`).
    Request,
    /// Enter EPR mode with this operational PDP in watts (`epr`).
    EnterEpr(u32),
    /// Leave EPR mode (`eprexit`).
    ExitEpr,
    /// Ask the source for its capabilities again (`getcaps`).
    GetCaps,
}

/// A contract accepted by the source.
#[derive(Clone, Copy)]
pub struct Contract {
    pub position: u8,
    pub mv: u32,
    pub ma: u32,
    pub epr_request: bool,
    /// A PPS (APDO) contract: `mv` is the programmed voltage, `ma` the
    /// operating current, which the source holds as its Current Limit.
    pub pps: bool,
    /// An EPR AVS contract: `mv` is the requested voltage (100 mV steps).
    pub avs: bool,
}

pub struct State {
    /// "CC1", "CC2", or None when detached.
    pub attached: Option<&'static str>,
    pub epr_mode: bool,
    pub contract: Option<Contract>,
    pub caps: Option<SourceCapabilities>,
    /// What `req` asked for; applied to every negotiation, kept across attaches.
    pub target_mv: u32,
    pub target_ma: u32,
    /// `pps` rather than `req`: request the SPR PPS APDO at target_mv.
    pub target_pps: bool,
    /// `avs` rather than `req`: request the EPR AVS APDO at target_mv (EPR mode only).
    pub target_avs: bool,
    pub contracts: u32,
    pub hard_resets: u32,
    pub epr_failures: u32,

    /// VBUS from the shield divider (PA0) [mV]; saturated above ~19.8 V.
    pub vbus_mv: u32,
    pub vbus_saturated: bool,
    /// VBUS current from the TCPP02's IANA output [mA], untrimmed.
    pub ibus_ma: u32,
    /// TCPP02 answered and is in Normal mode.
    pub tcpp_ok: bool,
    /// TCPP02 flag register fault bits, FLGn low, or I2C failure.
    pub tcpp_fault: bool,
    pub tcpp_flags: u8,
    /// TCPP02 ack register, read with the flags every 100 ms.
    pub tcpp_ack: u8,
    /// `tcpp <hex>`: control-register value for the link task to write once.
    pub tcpp_poke: Option<u8>,

    /// Renegotiation in progress (set by `req`/`epr`/caps/Hard Reset, cleared
    /// by the next contract).  Reported only: the host disarms the load.
    pub hold: bool,
}

pub const DEFAULT_TARGET_MV: u32 = 5000;
pub const DEFAULT_TARGET_MA: u32 = 500;
pub const MAX_TARGET_MV: u32 = 48_000;
pub const MAX_TARGET_MA: u32 = 5_000;

pub static STATE: Mutex<CriticalSectionRawMutex, RefCell<State>> = Mutex::new(RefCell::new(State {
    attached: None,
    epr_mode: false,
    contract: None,
    caps: None,
    target_mv: DEFAULT_TARGET_MV,
    target_ma: DEFAULT_TARGET_MA,
    target_pps: false,
    target_avs: false,
    contracts: 0,
    hard_resets: 0,
    epr_failures: 0,
    vbus_mv: 0,
    vbus_saturated: false,
    ibus_ma: 0,
    tcpp_ok: false,
    tcpp_fault: false,
    tcpp_flags: 0,
    tcpp_ack: 0,
    tcpp_poke: None,
    hold: false,
}));

pub static CMD: Channel<CriticalSectionRawMutex, Cmd, 4> = Channel::new();
pub static OUT: Channel<CriticalSectionRawMutex, Line, 24> = Channel::new();

pub fn with_state<R>(f: impl FnOnce(&mut State) -> R) -> R {
    STATE.lock(|s| f(&mut s.borrow_mut()))
}

/// Queue a line for the host.  Drops it if the queue is full (the PD task
/// must never block on the UART).
pub fn emit_args(args: core::fmt::Arguments) {
    let mut line = Line::new();
    if line.write_fmt(args).is_err() {
        // Truncated: still send what fits.
    }
    evt_ring_push(line.as_bytes());
    let _ = OUT.try_send(line);
}

/// The last ~2 kB of emitted lines, `<ms> <line>\n`, for the host to read over
/// SWD after a failure (vbus_log.py --events): lines emitted between host
/// commands otherwise go to a UART nobody is reading.  `EVT_RING_HEAD` counts
/// bytes ever written; the ring holds the last EVT_RING_LEN of them.
pub const EVT_RING_LEN: usize = 2048;
#[unsafe(no_mangle)]
pub static mut EVT_RING: [u8; EVT_RING_LEN] = [0; EVT_RING_LEN];
#[unsafe(no_mangle)]
pub static EVT_RING_HEAD: core::sync::atomic::AtomicU32 = core::sync::atomic::AtomicU32::new(0);

fn evt_ring_push(text: &[u8]) {
    let mut ts = Line::new();
    let _ = write!(ts, "{} ", embassy_time::Instant::now().as_millis());
    cortex_m::interrupt::free(|_| {
        let mut h = EVT_RING_HEAD.load(core::sync::atomic::Ordering::Relaxed);
        for &b in ts.as_bytes().iter().chain(text).chain(b"\n") {
            unsafe { (*core::ptr::addr_of_mut!(EVT_RING))[h as usize % EVT_RING_LEN] = b };
            h = h.wrapping_add(1);
        }
        EVT_RING_HEAD.store(h, core::sync::atomic::Ordering::Relaxed);
    });
}

#[macro_export]
macro_rules! emit {
    ($($arg:tt)*) => { $crate::shared::emit_args(format_args!($($arg)*)) };
}
