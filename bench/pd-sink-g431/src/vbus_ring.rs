//! VBUS on PA0 and the TCPP02's VBUS current sense (IANA, PC1) sampled
//! continuously by ADC1 into a RAM ring by DMA, with no CPU involvement after
//! `start`.  The ring is interleaved: even indices VBUS, odd indices current
//! (two-rank scan, ring length even).  The host reads the ring over SWD while the
//! core runs (tools/bringup/vbus_log.py): `VBUS_RING` from the ELF and the
//! DMA1 channel 5 CNDTR register for the write position.
//!
//! Rate: ADC clock 170 MHz / 4 (embassy's prescaler for a 60 MHz maximum) =
//! 42.5 MHz; 640.5 + 12.5 cycles per conversion = 65.08 kSa/s raw; 4x hardware
//! oversampling (sum shifted right by 2, still 12 bits) = 16.27 kSa/s, one
//! sample per 61.4 us: 8.13 kSa/s per channel, a pair every 123 us.  The host also measures the rate from the counter.
//!
//! Registers are written directly (RM0440): embassy's ADC driver has no
//! continuous circular DMA mode for this chip at this commit.  `Adc` stays
//! owned by the link task so nothing else touches ADC1.
use core::ptr::{read_volatile, write_volatile};

pub const RING_LEN: usize = 6144;

/// Raw 12-bit samples, written by DMA only.
#[unsafe(no_mangle)]
pub static mut VBUS_RING: [u16; RING_LEN] = [0; RING_LEN];

/// VBUS divider x1000.  The shield's 200k/40k with 47k added across the 40k
/// (2026-12-11, for EPR range): (200 + 21.61) / 21.61 = 10.256 nominal, full scale 33.8 V.
/// Calibrated 2026-12-12 against a meter at 5/9/15/20 V (bench/results/2026-12-12/cal.json):
/// gain only, residual within 33 mV.
pub const VBUS_DIVIDER_X1000: u32 = 10_307;
/// IANA scale: 7 mohm shunt x 42 V/V = 294 mV per A, so uA per pin mV x 1000.
pub const ISENSE_UA_PER_MV_X1000: u32 = 3_401_361;

/// Host-readable description: magic ("VBI2": 2 interleaved channels), ring
/// length, DMA CNDTR address, VBUS divider x1000, IANA uA/mV x1000.
#[used]
#[unsafe(no_mangle)]
pub static VBUS_RING_INFO: [u32; 5] =
    [0x5642_4932, RING_LEN as u32, DMA1_CNDTR5, VBUS_DIVIDER_X1000, ISENSE_UA_PER_MV_X1000];

const ADC1: u32 = 0x5000_0000;
const ADC_CR: u32 = ADC1 + 0x08;
const ADC_CFGR: u32 = ADC1 + 0x0C;
const ADC_CFGR2: u32 = ADC1 + 0x10;
const ADC_SMPR1: u32 = ADC1 + 0x14;
const ADC_DIFSEL: u32 = ADC1 + 0xB0;
const ADC_SQR1: u32 = ADC1 + 0x30;
const ADC_DR: u32 = ADC1 + 0x40;

const DMA1: u32 = 0x4002_0000;
const DMA1_CCR5: u32 = DMA1 + 0x58;
const DMA1_CNDTR5: u32 = DMA1 + 0x5C;
const DMA1_CPAR5: u32 = DMA1 + 0x60;
const DMA1_CMAR5: u32 = DMA1 + 0x64;
/// DMAMUX1 channel 4 serves DMA1 channel 5.
const DMAMUX1_C4CR: u32 = 0x4002_0800 + 4 * 4;
const DMAMUX_REQ_ADC1: u32 = 5;

const RCC_AHB1ENR: u32 = 0x4002_1000 + 0x48;
const GPIOA_MODER: u32 = 0x4800_0000;
const GPIOC_MODER: u32 = 0x4800_0800;

unsafe fn rd(a: u32) -> u32 {
    unsafe { read_volatile(a as *const u32) }
}
unsafe fn wr(a: u32, v: u32) {
    unsafe { write_volatile(a as *mut u32, v) }
}
unsafe fn modify(a: u32, clear: u32, set: u32) {
    unsafe { wr(a, (rd(a) & !clear) | set) }
}

/// Starts ADC1 channels 1 (PA0) and 7 (PC1) in continuous, circular-DMA mode.  Call once,
/// after `Adc::new` has calibrated and enabled ADC1.
pub fn start() {
    unsafe {
        modify(GPIOA_MODER, 0, 0b11); // PA0 analog
        modify(GPIOC_MODER, 0, 0b11 << 2); // PC1 analog (IANA)
        modify(RCC_AHB1ENR, 0, (1 << 0) | (1 << 2)); // DMA1, DMAMUX1

        // ADC idle (embassy leaves it enabled, not converting).
        if rd(ADC_CR) & (1 << 2) != 0 {
            modify(ADC_CR, 0, 1 << 4); // ADSTP
            while rd(ADC_CR) & (1 << 2) != 0 {}
        }
        modify(ADC_DIFSEL, (1 << 1) | (1 << 7), 0); // both single-ended
        wr(ADC_SQR1, 1 | (1 << 6) | (7 << 12)); // L = 2 conversions: SQ1 = ch 1, SQ2 = ch 7
        // SMP1, SMP7 = 640.5 cycles (the divider is a ~20 kohm source now; IANA is buffered).
        modify(ADC_SMPR1, (0b111 << 3) | (0b111 << 21), (0b111 << 3) | (0b111 << 21));
        // ROVSE, OVSR = 4x (001), OVSS = shift 2.
        modify(ADC_CFGR2, 0x1FF, (1 << 0) | (0b001 << 2) | (2 << 5));
        // DMAEN, DMACFG circular, OVRMOD overwrite, CONT; RES 12 bit, right
        // aligned, software trigger (EXTEN 0).
        modify(
            ADC_CFGR,
            (0b11 << 3) | (0b11 << 10) | (1 << 15),
            (1 << 0) | (1 << 1) | (1 << 12) | (1 << 13),
        );

        wr(DMA1_CCR5, 0);
        wr(DMAMUX1_C4CR, DMAMUX_REQ_ADC1);
        wr(DMA1_CPAR5, ADC_DR);
        wr(DMA1_CMAR5, core::ptr::addr_of_mut!(VBUS_RING) as u32);
        wr(DMA1_CNDTR5, RING_LEN as u32);
        // 16-bit both sides, MINC, CIRC, periph -> memory, priority low, no IRQs.
        wr(DMA1_CCR5, (0b01 << 10) | (0b01 << 8) | (1 << 7) | (1 << 5) | 1);

        modify(ADC_CR, 0, 1 << 2); // ADSTART
    }
}

/// Write position (index of the next sample DMA will write).
fn head() -> usize {
    let left = unsafe { rd(DMA1_CNDTR5) } as usize;
    (RING_LEN - left) % RING_LEN
}

/// Latest completed sample of one channel: 0 = VBUS, 1 = current.
fn latest(ch: usize) -> u16 {
    let mut i = (head() + RING_LEN - 1) % RING_LEN;
    if i % 2 != ch {
        i = (i + RING_LEN - 1) % RING_LEN;
    }
    unsafe { read_volatile(core::ptr::addr_of!(VBUS_RING[i])) }
}

/// Latest VBUS sample.
pub fn latest_raw() -> u16 {
    latest(0)
}

/// Latest IANA (current sense) sample.
pub fn latest_isense_raw() -> u16 {
    latest(1)
}
