/**
 * @file    pd_policy.c
 * @brief   Source PDO table, request evaluation, EPR decisions, telemetry.
 *
 * See pd_policy.h.  The limits come from pd_bench_config.h.
 */

#include "pd_policy.h"
#include "pd_bench_config.h"
#include "regulator.h"
#include "dbg_trig.h"
#include "main.h"
#include "usbpd_def.h"
#include "usbpd_devices_conf.h"
#include <string.h>

/* The timer-server arm in usbpd_devices_conf.h is outside CubeMX's USER CODE
 * sections: a regeneration restores ST's racy version, which drops EPR
 * contracts (bench 2026-11-03, see the TIMX_SETEVENT comment there). */
#ifndef TIMX_SETEVENT
#error "usbpd_devices_conf.h was regenerated: re-apply TIMX_SETEVENT (atomic compare + flag clear)"
#endif

volatile PdStatus pd_status;

/* PD stack watchdog (pd_policy.h). */
volatile uint32_t pd_wd_enable = 1u;
static volatile PdWatchdog *const pd_wd = (volatile PdWatchdog *)PD_WD_ADDR;
_Static_assert(sizeof(PdWatchdog) <= 32u * 4u, "PdWatchdog must fit the 32 TAMP backup registers");
static bool     caps_sent_since_attach;
static uint32_t hard_resets_since_contract;

static uint32_t spr_pdo[PD_POLICY_MAX_SPR_PDO];
static uint32_t spr_count;
static uint32_t epr_pdo[PD_POLICY_MAX_EPR_PDO];
static uint32_t epr_count;
static uint32_t pps_position;   /* 0: no PPS APDO */
static uint32_t avs_position;   /* 0: no EPR AVS APDO */

/* iPpsCLMin, written over SWD for bench folds below 1 A (pd_bench_config.h). */
volatile uint32_t pd_pps_cl_min_ma = PD_PPS_CL_MIN_MA;

/* PDO 1 bits that only exist from PD 3.0 on (cleared for a PD 2.0 partner). */
#if defined(USBPDCORE_EPR)
#define PDO1_PD3_ONLY_BITS (USBPD_PDO_SRC_FIXED_UNCHUNK_SUPPORT_Msk | USBPD_PDO_SRC_FIXED_EPR_SUPPORT_Msk)
#else
#define PDO1_PD3_ONLY_BITS (USBPD_PDO_SRC_FIXED_UNCHUNK_SUPPORT_Msk)
#endif

/* RDO fields (USB PD R3.2 Table 6.22, Fixed and Variable RDO) */
#define RDO_POSITION(rdo)           (((rdo) >> 28) & 0xFu)
#define RDO_CAPABILITY_MISMATCH(rdo) (((rdo) >> 26) & 0x1u)
#define RDO_OPERATING_10MA(rdo)     (((rdo) >> 10) & 0x3FFu)
#define RDO_MAX_OPERATING_10MA(rdo) ((rdo) & 0x3FFu)
/* PPS RDO fields (Table 6.25) */
#define RDO_PPS_20MV(rdo)           (((rdo) >> 9) & 0xFFFu)
#define RDO_PPS_50MA(rdo)           ((rdo) & 0x7Fu)
/* EPR AVS RDO fields (Table 6.26): output voltage in 25 mV units */
#define RDO_AVS_25MV(rdo)           (((rdo) >> 9) & 0xFFFu)
#define RDO_AVS_50MA(rdo)           ((rdo) & 0x7Fu)

/* EPR AVS APDO (Table 6.13): bits 29..28 = 01b; the library's masks for it
 * are built on the PPS positions, so the fields are spelled out here. */
#define AVS_MAX_100MV(pdo)          (((pdo) >> 17) & 0x1FFu)
#define AVS_MIN_100MV(pdo)          (((pdo) >> 8) & 0xFFu)
#define AVS_PDP_W(pdo)              ((pdo) & 0xFFu)

static bool is_epr_avs_apdo(uint32_t pdo)
{
    return (pdo & USBPD_PDO_TYPE_Msk) == USBPD_PDO_TYPE_APDO && ((pdo >> 28) & 0x3u) == 1u;
}

static uint32_t epr_avs_apdo(uint32_t min_mv, uint32_t max_mv, uint32_t pdp_w)
{
    return USBPD_PDO_TYPE_APDO
         | (1u << 28)                               /* EPR AVS */
         | ((max_mv / 100u) & 0x1FFu) << 17
         | ((min_mv / 100u) & 0xFFu) << 8
         | (pdp_w & 0xFFu);                         /* peak current 00b: equal */
}

/* Most an AVS contract may draw at mv: PDP / V, at most PD_EPR_AVS_MAX_MA. */
static uint32_t avs_max_ma(uint32_t pdo, uint32_t mv)
{
    uint32_t ma = (mv != 0u) ? AVS_PDP_W(pdo) * 1000000u / mv : 0u;
    return (ma < PD_EPR_AVS_MAX_MA) ? ma : PD_EPR_AVS_MAX_MA;
}

static bool is_pps_apdo(uint32_t pdo)
{
    return (pdo & USBPD_PDO_TYPE_Msk) == USBPD_PDO_TYPE_APDO &&
           ((pdo & USBPD_PDO_SRC_APDO_PPS_Msk) >> USBPD_PDO_SRC_APDO_PPS_Pos) == USBPD_PDO_SRC_APDO_PPS;
}

static uint32_t pps_apdo(uint32_t min_mv, uint32_t max_mv, uint32_t ma)
{
    return USBPD_PDO_TYPE_APDO
         | (USBPD_PDO_SRC_APDO_PPS << USBPD_PDO_SRC_APDO_PPS_Pos)
         | USBPD_PDO_SRC_APDO_PPS_PWR_LIMITED_CLEAR
         | (((max_mv / 100u) << USBPD_PDO_SRC_APDO_MAX_VOLTAGE_Pos) & USBPD_PDO_SRC_APDO_MAX_VOLTAGE_Msk)
         | (((min_mv / 100u) << USBPD_PDO_SRC_APDO_MIN_VOLTAGE_Pos) & USBPD_PDO_SRC_APDO_MIN_VOLTAGE_Msk)
         | ((ma / 50u) & USBPD_PDO_SRC_APDO_MAX_CURRENT_Msk);
}

static uint32_t apdo_max_mv(uint32_t pdo)
{
    return ((pdo & USBPD_PDO_SRC_APDO_MAX_VOLTAGE_Msk) >> USBPD_PDO_SRC_APDO_MAX_VOLTAGE_Pos) * 100u;
}

static uint32_t apdo_min_mv(uint32_t pdo)
{
    return ((pdo & USBPD_PDO_SRC_APDO_MIN_VOLTAGE_Msk) >> USBPD_PDO_SRC_APDO_MIN_VOLTAGE_Pos) * 100u;
}

static uint32_t apdo_max_ma(uint32_t pdo)
{
    return (pdo & USBPD_PDO_SRC_APDO_MAX_CURRENT_Msk) * 50u;
}

static uint32_t fixed_pdo(uint32_t mv, uint32_t ma)
{
    return USBPD_PDO_TYPE_FIXED
         | (((mv / 50u) << USBPD_PDO_SRC_FIXED_VOLTAGE_Pos) & USBPD_PDO_SRC_FIXED_VOLTAGE_Msk)
         | ((ma / 10u) & USBPD_PDO_SRC_FIXED_MAX_CURRENT_Msk);
}

/* Voltage of a fixed PDO, the maximum of a PPS or AVS APDO. */
static uint32_t pdo_mv(uint32_t pdo)
{
    if (is_pps_apdo(pdo)) { return apdo_max_mv(pdo); }
    if (is_epr_avs_apdo(pdo)) { return AVS_MAX_100MV(pdo) * 100u; }
    return ((pdo & USBPD_PDO_SRC_FIXED_VOLTAGE_Msk) >> USBPD_PDO_SRC_FIXED_VOLTAGE_Pos) * 50u;
}

static uint32_t pdo_max_10ma(uint32_t pdo)
{
    return pdo & USBPD_PDO_SRC_FIXED_MAX_CURRENT_Msk;
}

void pd_policy_init(void)
{
    spr_count = 0u;
    epr_count = 0u;

    /* PDO 1: vSafe5V.  The capability bits live only here.  Dual-Role Data
     * is not advertised: DPM_USER_Settings has PE_DataSwap = FALSE, so a
     * DR_Swap would be answered Not_Supported anyway.                     */
    uint32_t pdo1 = fixed_pdo(5000u, PD_SRC_MAX_CURRENT_MA)
                  | USBPD_PDO_SRC_FIXED_PEAKCURRENT_EQUAL
                  | USBPD_PDO_SRC_FIXED_UNCHUNK_NOT_SUPPORTED
                  | USBPD_PDO_SRC_FIXED_DRD_NOT_SUPPORTED
                  | USBPD_PDO_SRC_FIXED_USBCOMM_NOT_SUPPORTED
                  | USBPD_PDO_SRC_FIXED_EXT_POWER_NOT_AVAILABLE
                  | USBPD_PDO_SRC_FIXED_USBSUSPEND_NOT_SUPPORTED
                  | USBPD_PDO_SRC_FIXED_DRP_NOT_SUPPORTED;
#if defined(USBPDCORE_EPR)
    if (PD_EPR_ENABLE)
    {
        pdo1 |= USBPD_PDO_SRC_FIXED_EPR_SUPPORTED;
    }
#endif
    spr_pdo[spr_count++] = pdo1;

    if (PD_SRC_PDO_9V_ENABLE)  { spr_pdo[spr_count++] = fixed_pdo( 9000u, PD_SRC_MAX_CURRENT_MA); }
    if (PD_SRC_PDO_15V_ENABLE) { spr_pdo[spr_count++] = fixed_pdo(15000u, PD_SRC_MAX_CURRENT_MA); }
    if (PD_SRC_PDO_20V_ENABLE) { spr_pdo[spr_count++] = fixed_pdo(20000u, PD_SRC_MAX_CURRENT_MA); }
    if (PD_SRC_PDO_24V_ENABLE) { spr_pdo[spr_count++] = fixed_pdo(24000u, PD_SRC_MAX_CURRENT_MA); }
    /* APDOs follow the fixed PDOs (R3.2 6.4.1). */
    pps_position = 0u;
    if (PD_SRC_APDO_PPS_ENABLE)
    {
        spr_pdo[spr_count++] = pps_apdo(PD_PPS_MIN_MV, PD_PPS_MAX_MV, PD_PPS_MAX_MA);
        pps_position = spr_count;
    }

#if defined(USBPDCORE_EPR)
    if (PD_EPR_ENABLE && PD_EPR_PDO_28V_ENABLE)
    {
        epr_pdo[epr_count++] = fixed_pdo(28000u, PD_EPR_28V_CURRENT_MA);
    }
    if (PD_EPR_ENABLE && PD_EPR_PDO_36V_ENABLE)
    {
        epr_pdo[epr_count++] = fixed_pdo(36000u, PD_EPR_36V_CURRENT_MA);
    }
    if (PD_EPR_ENABLE && PD_EPR_PDO_48V_ENABLE)
    {
        epr_pdo[epr_count++] = fixed_pdo(48000u, PD_EPR_48V_CURRENT_MA);
    }
    /* The AVS APDO follows the fixed EPR PDOs (R3.2 6.5.15.1). */
    avs_position = 0u;
    if (PD_EPR_ENABLE && PD_EPR_AVS_ENABLE)
    {
        epr_pdo[epr_count++] = epr_avs_apdo(PD_EPR_AVS_MIN_MV, PD_EPR_AVS_MAX_MV, PD_EPR_AVS_PDP_W);
        avs_position = PD_POLICY_FIRST_EPR_POS + epr_count - 1u;
    }
#endif

    memset((void *)&pd_status, 0, sizeof(pd_status));
    pd_status.magic         = PD_STATUS_MAGIC;
    pd_status.version       = PD_STATUS_VERSION;
#if defined(USBPDCORE_EPR)
    pd_status.lib_epr       = 1u;
    pd_status.epr_offered   = PD_EPR_ENABLE ? 1u : 0u;
#endif
    pd_status.pps_position  = pps_position;
    pd_status.spr_pdo_count = spr_count;
    pd_status.epr_pdo_count = epr_count;
    for (uint32_t i = 0u; i < spr_count; i++) { pd_status.spr_pdo[i] = spr_pdo[i]; }
    for (uint32_t i = 0u; i < epr_count; i++) { pd_status.epr_pdo[i] = epr_pdo[i]; }

    /* Backup registers: APB clock for access, DBP for writes. */
    __HAL_RCC_RTCAPB_CLK_ENABLE();
    HAL_PWR_EnableBkUpAccess();
    if (pd_wd->magic != PD_WD_MAGIC)   /* power-on: the registers read 0 */
    {
        volatile uint32_t *word = (volatile uint32_t *)pd_wd;   /* word access only */
        for (uint32_t i = 0u; i < sizeof(*pd_wd) / 4u; i++) { word[i] = 0u; }
        pd_wd->magic = PD_WD_MAGIC;
    }
    if (pd_wd->reboot_pending != 0u)
    {
        pd_wd->reboot_pending = 0u;
        pd_status_event(PD_EV_WD_REBOOT);
    }
}

void pd_policy_get_spr_pdos(uint8_t *dst, uint32_t *size_bytes, bool pd2_partner)
{
    for (uint32_t i = 0u; i < spr_count; i++)
    {
        uint32_t pdo = spr_pdo[i];
        if (i == 0u && pd2_partner)
        {
            pdo &= ~PDO1_PD3_ONLY_BITS;
        }
        memcpy(dst + 4u * i, &pdo, 4u);
    }
    *size_bytes = 4u * spr_count;
}

void pd_policy_get_epr_pdos(uint8_t *dst, uint32_t *size_bytes)
{
    memcpy(dst, epr_pdo, 4u * epr_count);
    *size_bytes = 4u * epr_count;
}

bool pd_policy_lookup(uint32_t position, uint32_t *pdo)
{
    if (position >= 1u && position <= spr_count)
    {
        *pdo = spr_pdo[position - 1u];
        return true;
    }
    if (position >= PD_POLICY_FIRST_EPR_POS &&
        position < PD_POLICY_FIRST_EPR_POS + epr_count)
    {
        *pdo = epr_pdo[position - PD_POLICY_FIRST_EPR_POS];
        return true;
    }
    return false;
}

PdRdoResult pd_policy_evaluate_rdo(uint32_t rdo, bool epr_mode, PdContract *contract)
{
    uint32_t position = RDO_POSITION(rdo);
    uint32_t pdo;
    PdRdoResult result;

    if (!pd_policy_lookup(position, &pdo))
    {
        result = PD_RDO_BAD_POSITION;
    }
    else if (position >= PD_POLICY_FIRST_EPR_POS && !epr_mode)
    {
        result = PD_RDO_EPR_OUTSIDE_EPR;
    }
    else if (is_pps_apdo(pdo))
    {
        /* PPS RDO: voltage in 20 mV units, operating current in 50 mA. */
        uint32_t mv = RDO_PPS_20MV(rdo) * 20u;
        uint32_t ma = RDO_PPS_50MA(rdo) * 50u;
        if (epr_mode)
        {
            result = PD_RDO_PPS_IN_EPR;
        }
        else if (mv < apdo_min_mv(pdo) || mv > apdo_max_mv(pdo))
        {
            result = PD_RDO_PPS_VOLTAGE;
        }
        else if (ma > apdo_max_ma(pdo))
        {
            result = PD_RDO_OVER_CURRENT;
        }
        else
        {
            contract->pdo          = pdo;
            contract->position     = position;
            contract->voltage_mv   = mv;
            contract->operating_ma = ma;
            contract->max_ma       = pd_policy_pps_cl_ma(ma);
            contract->pps          = true;
            contract->avs          = false;
            result = PD_RDO_ACCEPT;
        }
    }
    else if (is_epr_avs_apdo(pdo))
    {
        /* EPR AVS RDO: voltage in 25 mV units (100 mV steps), current in 50 mA.
         * Only reachable in EPR mode (position >= 8, checked above). */
        uint32_t mv = RDO_AVS_25MV(rdo) * 25u;
        uint32_t ma = RDO_AVS_50MA(rdo) * 50u;
        if (mv < AVS_MIN_100MV(pdo) * 100u || mv > AVS_MAX_100MV(pdo) * 100u)
        {
            result = PD_RDO_AVS_VOLTAGE;
        }
        else if (ma > avs_max_ma(pdo, mv))
        {
            result = PD_RDO_OVER_CURRENT;
        }
        else
        {
            contract->pdo          = pdo;
            contract->position     = position;
            contract->voltage_mv   = mv;
            contract->operating_ma = ma;
            contract->max_ma       = avs_max_ma(pdo, mv);
            contract->pps          = false;
            contract->avs          = true;
            result = PD_RDO_ACCEPT;
        }
    }
    else if ((pdo & USBPD_PDO_TYPE_Msk) != USBPD_PDO_TYPE_FIXED)
    {
        result = PD_RDO_NOT_FIXED;
    }
    else if (RDO_OPERATING_10MA(rdo) > pdo_max_10ma(pdo) ||
             (RDO_MAX_OPERATING_10MA(rdo) > pdo_max_10ma(pdo) && !RDO_CAPABILITY_MISMATCH(rdo)))
    {
        result = PD_RDO_OVER_CURRENT;
    }
    else
    {
        contract->pdo          = pdo;
        contract->position     = position;
        contract->voltage_mv   = pdo_mv(pdo);
        contract->operating_ma = RDO_OPERATING_10MA(rdo) * 10u;
        contract->max_ma       = RDO_MAX_OPERATING_10MA(rdo) * 10u;
        contract->pps          = false;
        contract->avs          = false;
        result = PD_RDO_ACCEPT;
    }

    pd_status.last_rdo        = rdo;
    pd_status.last_rdo_result = (uint32_t)result;
    return result;
}

bool pd_policy_epr_entry_allowed(void)
{
    return PD_EPR_ENABLE && regulator_get_state() != REGULATOR_STATE_FAULT;
}

uint32_t pd_policy_max_offered_mv(void)
{
    uint32_t max_mv = 0u;
    for (uint32_t i = 0u; i < spr_count; i++)
    {
        if (pdo_mv(spr_pdo[i]) > max_mv) { max_mv = pdo_mv(spr_pdo[i]); }
    }
    for (uint32_t i = 0u; i < epr_count; i++)
    {
        if (pdo_mv(epr_pdo[i]) > max_mv) { max_mv = pdo_mv(epr_pdo[i]); }
    }
    return max_mv;
}

uint32_t pd_policy_pps_position(void)
{
    return pps_position;
}

uint32_t pd_policy_avs_position(void)
{
    return avs_position;
}

uint32_t pd_policy_contract_ilim_ma(uint32_t position, uint32_t mv)
{
    uint32_t pdo;
    if (!pd_policy_lookup(position, &pdo))
    {
        return 0u;
    }
    if (is_epr_avs_apdo(pdo))
    {
        return avs_max_ma(pdo, mv);
    }
    if ((pdo & USBPD_PDO_TYPE_Msk) == USBPD_PDO_TYPE_FIXED)
    {
        return pdo_max_10ma(pdo) * 10u;
    }
    return 0u;
}

uint32_t pd_policy_pps_cl_ma(uint32_t operating_ma)
{
    uint32_t cl_min = pd_pps_cl_min_ma;
    return (operating_ma > cl_min) ? operating_ma : cl_min;
}

static void watchdog_trip(uint32_t reason)
{
    uint32_t primask = __get_PRIMASK();
    __disable_irq();
    pd_wd->trips++;
    pd_wd->last_reason          = reason;
    pd_wd->last_uptime_ms       = HAL_GetTick();
    pd_wd->last_regulator_state = (uint32_t)regulator_get_state();
    uint32_t n = pd_status.ev_count;
    for (uint32_t i = 0u; i < PD_WD_EVENTS; i++)
    {
        uint32_t age = PD_WD_EVENTS - i;   /* PD_WD_EVENTS = oldest, 1 = newest */
        pd_wd->last_events[i] = (n >= age) ? pd_status.ev_code[(n - age) % PD_STATUS_EVENTS] : 0u;
    }
    if (pd_wd_enable == 0u ||
        pd_wd->last_regulator_state == (uint32_t)REGULATOR_STATE_FAULT ||
        pd_wd->reboots_since_contract >= PD_WD_REBOOT_LIMIT)
    {
        pd_wd->held++;
        __set_PRIMASK(primask);
        return;
    }
    pd_wd->reboots++;
    pd_wd->reboots_since_contract++;
    pd_wd->reboot_pending = 1u;
    NVIC_SystemReset();
}

static void watchdog_on_event(uint32_t code)
{
    switch (code)
    {
    case USBPD_NOTIFY_USBSTACK_START:
    case PD_EV_CAD_BASE | USBPD_CAD_EVENT_ATTACHED:
    case PD_EV_CAD_BASE | USBPD_CAD_EVENT_ATTEMC:
        caps_sent_since_attach = false;
        break;
    case USBPD_NOTIFY_HARDRESET_RX:
    case USBPD_NOTIFY_HARDRESET_TX:
        caps_sent_since_attach = false;
        if (++hard_resets_since_contract >= PD_WD_HARD_RESET_LIMIT)
        {
            hard_resets_since_contract = 0u;
            watchdog_trip(PD_WD_REASON_HARD_RESETS);
        }
        break;
    case USBPD_NOTIFY_SRCCAP_SENT:
        caps_sent_since_attach = true;
        break;
    case USBPD_NOTIFY_POWER_EXPLICIT_CONTRACT:
        hard_resets_since_contract = 0u;
        pd_wd->reboots_since_contract = 0u;
        break;
    case USBPD_NOTIFY_STATE_SRC_READY:
        if (!caps_sent_since_attach)
        {
            watchdog_trip(PD_WD_REASON_READY_WITHOUT_CAPS);
        }
        break;
    default:
        break;
    }
}

void pd_status_event(uint32_t code)
{
    uint32_t primask = __get_PRIMASK();
    __disable_irq();
    /* A repeat of the newest entry is not stored: IsPowerReady polls every
     * 2 ms while VBUS decays, and 19 of them pushed the event that started
     * an EPR 28 V hard reset out of the ring (2026-11-03). */
    if (pd_status.ev_count == 0u ||
        pd_status.ev_code[(pd_status.ev_count - 1u) % PD_STATUS_EVENTS] != code)
    {
        uint32_t slot = pd_status.ev_count % PD_STATUS_EVENTS;
        pd_status.ev_tick[slot] = HAL_GetTick();
        pd_status.ev_code[slot] = code;
        pd_status.ev_count++;
    }
    __set_PRIMASK(primask);
    if (code == USBPD_NOTIFY_HARDRESET_RX || code == USBPD_NOTIFY_HARDRESET_TX)
    {
        dbg_trig_fire(DBG_TRIG_HARD_RESET);
    }
    else if (code == PD_EV_SETUP_POWER)
    {
        dbg_trig_fire(DBG_TRIG_SETUP_POWER);
    }
    /* After the store, so a trip's snapshot ends with this event. */
    watchdog_on_event(code);
}
