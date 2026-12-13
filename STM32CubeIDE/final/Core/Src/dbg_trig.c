/**
 * @file    dbg_trig.c
 * @brief   Scope trigger output on PC10; see dbg_trig.h.
 */
#include "dbg_trig.h"
#include "main.h"
#include "regulator.h"
#include "adc_monitor.h"
#include "pd_interface.h"

volatile uint32_t dbg_trig_mask  = DBG_TRIG_MASK_DEFAULT;
volatile uint32_t dbg_trig_count = 0u;
volatile uint32_t dbg_trig_last  = 0u;

static volatile uint32_t high_tick;
static volatile uint8_t  high;
static uint32_t level_state;     /* DBG_TRIG_VOUT_* currently true */
static uint32_t last_mode = 0xFFu;
static uint32_t settled_since;   /* last tick the setpoint was off the target */

void dbg_trig_init(void)
{
    __HAL_RCC_GPIOC_CLK_ENABLE();
    GPIOC->BSRR = GPIO_PIN_10 << 16u;      /* low before it becomes an output */
    GPIO_InitTypeDef g = {0};
    g.Pin   = GPIO_PIN_10;
    g.Mode  = GPIO_MODE_OUTPUT_PP;
    g.Pull  = GPIO_NOPULL;
    g.Speed = GPIO_SPEED_FREQ_HIGH;
    HAL_GPIO_Init(GPIOC, &g);
}

void dbg_trig_fire(uint32_t bit)
{
    if ((dbg_trig_mask & bit) == 0u || high)
    {
        return;
    }
    GPIOC->BSRR = GPIO_PIN_10;
    high_tick = HAL_GetTick();
    high = 1u;
    dbg_trig_last = bit;
    dbg_trig_count++;
}

void dbg_trig_poll(void)
{
    if (high && (HAL_GetTick() - high_tick) >= DBG_TRIG_HOLD_MS)
    {
        GPIOC->BSRR = GPIO_PIN_10 << 16u;
        high = 0u;
    }

    const bool running = regulator_get_state() == REGULATOR_STATE_RUNNING;
    const uint32_t set = regulator_commanded_mv;
    const uint32_t v   = adc_measurements.v_out_mv;
    const uint32_t tol = set * DBG_TRIG_PCT / 100u;
    const uint32_t t = HAL_GetTick();
    const bool at_target = running && set != 0u && set == target_voltage_mv;
    if (!at_target) { settled_since = t; }
    const bool armed = at_target && (t - settled_since) >= DBG_TRIG_SETTLE_MS;
    uint32_t now = 0u;
    if (armed && v > set + tol) { now |= DBG_TRIG_VOUT_HIGH; }
    if (armed && v + tol < set) { now |= DBG_TRIG_VOUT_LOW; }
    const uint32_t rising = now & ~level_state;   /* edge on entering the band only */
    level_state = now;
    if (rising & DBG_TRIG_VOUT_HIGH) { dbg_trig_fire(DBG_TRIG_VOUT_HIGH); }
    if (rising & DBG_TRIG_VOUT_LOW)  { dbg_trig_fire(DBG_TRIG_VOUT_LOW); }

    const uint32_t mode = running ? (uint32_t)regulator_get_mode() : 0xFFu;
    if (running && last_mode != 0xFFu && mode != last_mode) { dbg_trig_fire(DBG_TRIG_MODE_CHANGE); }
    last_mode = mode;
}
