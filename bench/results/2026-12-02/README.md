# 2026-12-02: PD stack watchdog

Image: `build/EprPps`, ELF sha1 6915d871 (mode 0 default, as 0317ad9a, plus the watchdog).

## What it catches

The PD stack has got stuck three times (2026-11-30 twice, 2026-12-01 once), each time after a Hard Reset. From then on:
- each attach went `CAD_ATTEMC` -> `POWER_STATE_CHANGE` -> `STATE_SRC_READY` within 3 ms;
- no `SRCCAP_SENT` and no `SETUP_POWER`;
- the sink's SinkWaitCap expired and it hard-reset, over and over;
- only a G474 reset recovered it.

A working source cannot reach Ready without sending Source_Capabilities first.

`pd_wd` (Core/Inc/pd_policy.h, Core/Src/pd_policy.c) runs only inside `pd_status_event()`, on events the stack
already reports. It uses no timer and no polling, so it costs nothing while the link idles. It trips on:
- `SRC_READY_WITHOUT_SOURCE_CAPS`: `STATE_SRC_READY` with no `SRCCAP_SENT` since the last stack start, attach or
  Hard Reset. This is the observed signature.
- `HARD_RESET_STREAK`: 5 Hard Resets with no explicit contract between them. This is a backstop for other stuck
  states.

On a trip it records the cause, the uptime, the regulator state and the last 16 events. It then reboots the MCU,
the same recovery as `bu probe reset`. The record lives in the TAMP backup registers (0x40002500, 25 of 32
words). They survive the reboot, clear at power-on, and need no linker-script or `.ioc` change, so a CubeMX
regeneration can't drop the record. (CubeMX rewrites the `.ld` files, so a first version on a `.noinit` linker
section was dropped.)

It records but does not reset in three cases:
- the regulator is latched in FAULT, because a reset would clear the fault;
- after 3 resets with no contract between them, so it can't boot-loop;
- `pd_wd_enable` is 0 (written over SWD).

`bu pd status` shows the record under `watchdog`, with a diagnosis line. A reboot caused by the watchdog logs
`WD_REBOOT` as its first event. `stress.py` logs `wd_trips` in every snapshot.

## Bench check

- **No false trips:** no trip:
  - fixed 9/15/20/5 V;
  - PPS 7.0/9.38/15.38/9.38/5.0 V;
  - EPR entry, 28 V, 9 V and exit;
  - 3 detach/attach cycles.
- **Injected trip:** with a 9 V contract up, `wd_caps_sent` was cleared over SWD, then 15 V was requested.
  - The next `STATE_SRC_READY` tripped `SRC_READY_WITHOUT_SOURCE_CAPS`, and the MCU reset.
  - The record survived the reboot (`reboots` 1), and the first event after boot was `WD_REBOOT`.
  - The sink re-attached and had its 15 V contract back about 2 s after the request.
- **Disabled:** with `pd_wd_enable` 0, the same injection counted one `held` trip, the 9 V contract went through,
  and there was no reset.
  - A held trip leaves the stuck condition in place. When `pd_wd_enable` went back to 1, the next contract (5 V)
    tripped again and rebooted the MCU, as designed. The record then read trips 3, reboots 2, held 1. That last
    reboot was missed at the time and found on 12-02 while re-checking the record.

Not tested on hardware: the FAULT hold, the streak limit and `HARD_RESET_STREAK`. These are a few lines each and
take the same `held` path. The real stuck state hasn't come back since, so the watchdog has not yet caught one in
the wild.

End state: IDLE, no fault, sink Rd off with a 5 V target, `pd_wd_enable` 1.

## Regeneration from the .ioc (PR #10 review)

The CubeMX dry run on f2976de refused `--apply`. Where each finding ended up:
- **Sources, tracer priorities:** the hand-written sources and the tracer IRQ priorities moved to the root
  `CMakeLists.txt`, which CubeMX generates once and never rewrites. `tracer_emb_conf.h` and
  `cmake/stm32cubemx/CMakeLists.txt` are back to CubeMX's output.
- **FreeRTOS:**
  - The heap is in the .ioc (20000).
  - The malloc-failed and stack-overflow hook settings are in `FreeRTOSConfig.h` USER CODE.
- **USB-PD library and files:** the USB-PD core v5.4.1 and `Utilities/GUI_INTERFACE` are listed in
  `cubemx_exempt.txt`, with `usbpd_devices_conf.h` (UCPD1 priority 5, atomic `TIMX_SETEVENT`) and
  `usbpd_dpm_core.c` (the EPR callback). `bu cubemx generate` keeps the project's copy of these and reports
  CubeMX's version as `exempt_diffs`. The core's tPSSourceOn/Off values therefore stay v5.4.1's.
- **Whitespace:** whitespace-only USER CODE changes (the 34 `stm32g4xx_it.c` entries) no longer count as lost.

Image f9a2d34c (same code; the link order changed, text +4 bytes):
- smoke test with a 5 V attach, 9 V, 20 V, PPS 12.34 V, EPR entry and 28 V, with no Hard Reset and no
  watchdog trip;
- the hook calls and the tracer priority define were checked in the ELF and the compile commands.

CubeMX is not installed on the Pi, so the dry run has to be repeated where it is.

### Regeneration check on framework16 (over the tailnet, 14d1290 with Utilities/TRACER_EMB exempt)

- **Dry run** (CubeMX 21.6 s; it needs an X display, so it used the desktop session's Xwayland `:0`):
  - `ok: true`, `user_code_lost` empty;
  - `exempt_diffs`: only the exempt paths (23 files);
  - `generated_diffs`: only the order of `ADC1.IPParameters` in `final.ioc` (`CommonPathInternal` moved to
    the end), now adopted in the .ioc.
- **Apply** in a throwaway git worktree:
  - `stm32g4xx_it.c` and `cmake/stm32cubemx/CMakeLists.txt` changed in line endings and whitespace only;
  - EprPps and Debug built with 0 errors;
  - the EprPps flash image is byte-identical to the un-regenerated tree built at the same path.
