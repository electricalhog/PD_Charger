/**
 * @file    dbg_trig.h
 * @brief   Scope trigger output for bench runs (2026-12-10).
 *
 * PC10 (NUCLEO-G474RE Morpho CN7-1; GND at CN7-8 or CN7-19) goes high when an
 * enabled event happens and back low DBG_TRIG_HOLD_MS later (pd_vbus_poll, so
 * 2-12 ms), or at once if the event is a level that clears.  The rising edge is
 * the trigger.  PC10 is not used in final.ioc; it is set up here, not by CubeMX.
 *
 * dbg_trig_mask (RAM, `bu mem write dbg_trig_mask <bits> --type u32`) picks the
 * events; dbg_trig_count counts edges sent, dbg_trig_last the bit that fired.
 */
#ifndef DBG_TRIG_H
#define DBG_TRIG_H

#include <stdint.h>

#define DBG_TRIG_HARD_RESET  (1u << 0)  /**< PD Hard Reset sent or received          */
#define DBG_TRIG_SETUP_POWER (1u << 1)  /**< PE starts a new contract (SetupNewPower) */
#define DBG_TRIG_FAULT       (1u << 2)  /**< regulator FAULT latched                  */
#define DBG_TRIG_VOUT_HIGH   (1u << 3)  /**< V_out above the setpoint by DBG_TRIG_PCT  */
#define DBG_TRIG_VOUT_LOW    (1u << 4)  /**< V_out below the setpoint by DBG_TRIG_PCT  */
#define DBG_TRIG_MODE_CHANGE (1u << 5)  /**< regulator mode (buck / buck-boost / boost) changed */

#define DBG_TRIG_MASK_DEFAULT (DBG_TRIG_HARD_RESET | DBG_TRIG_FAULT)
#define DBG_TRIG_PCT          5u
#define DBG_TRIG_HOLD_MS      2u
/** V_out window armed only once the setpoint has reached the target and stayed
 *  there this long (soft start and slews tripped it, 2026-12-11). */
#define DBG_TRIG_SETTLE_MS   50u

extern volatile uint32_t dbg_trig_mask;
extern volatile uint32_t dbg_trig_count;
extern volatile uint32_t dbg_trig_last;

void dbg_trig_init(void);
/** Raise PC10 if `bit` is enabled.  ISR-safe (one BSRR write). */
void dbg_trig_fire(uint32_t bit);
/** Pin back low after the hold; the V_out and mode checks (10 ms poll). */
void dbg_trig_poll(void);

#endif /* DBG_TRIG_H */
