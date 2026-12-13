/**
 * @file    pd_policy.h
 * @brief   Source PDO table, request evaluation, EPR decisions, and the
 *          pd_status telemetry block read over SWD by `bu pd status`.
 *
 * The PDO table is built at start-up from pd_bench_config.h, so the offered
 * capabilities do not depend on the CubeMX-generated usbpd_pdo_defs.h.
 * Object positions follow USB PD R3.2 §6.4.1: 1..7 are SPR PDOs, 8..13 are
 * EPR PDOs and only valid in an EPR_Request while in EPR mode.
 */

#ifndef PD_POLICY_H
#define PD_POLICY_H

#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PD_POLICY_MAX_SPR_PDO   7u
#define PD_POLICY_MAX_EPR_PDO   6u
#define PD_POLICY_FIRST_EPR_POS 8u

/** Outcome of pd_policy_evaluate_rdo(); also kept in pd_status. */
typedef enum
{
    PD_RDO_ACCEPT              = 0u,
    PD_RDO_BAD_POSITION        = 1u, /**< no PDO at that object position        */
    PD_RDO_EPR_OUTSIDE_EPR     = 2u, /**< position >= 8 while not in EPR mode    */
    PD_RDO_NOT_FIXED           = 3u, /**< only fixed PDOs are offered            */
    PD_RDO_OVER_CURRENT        = 4u, /**< operating/max current above the PDO    */
    PD_RDO_PPS_VOLTAGE         = 5u, /**< PPS voltage outside the APDO range     */
    PD_RDO_PPS_IN_EPR          = 6u, /**< PPS request in EPR mode (R3.2 2.8.2)   */
    PD_RDO_AVS_VOLTAGE         = 7u  /**< AVS voltage outside the APDO range     */
} PdRdoResult;

/** Contract derived from an accepted RDO. */
typedef struct
{
    uint32_t pdo;          /**< the PDO the RDO points to          */
    uint32_t position;     /**< object position, 1..13             */
    uint32_t voltage_mv;
    uint32_t operating_ma; /**< PPS: the RDO operating current         */
    uint32_t max_ma;       /**< PPS: the Current Limit (operating
                                current, at least pd_pps_cl_min_ma)   */
    bool     pps;          /**< the RDO is a PPS (APDO) request      */
    bool     avs;          /**< the RDO is an EPR AVS request        */
} PdContract;

#define PD_STATUS_MAGIC      0x54534450u   /* "PDST" little-endian */
#define PD_STATUS_VERSION    2u
#define PD_STATUS_EVENTS     32u

/**
 * pd_status — telemetry for `bu pd status`.  Every field is a 32-bit word
 * so the host decodes it without the ELF's struct layout; the order is part
 * of PD_STATUS_VERSION.  Written from the PD tasks and the default task,
 * read only by the debugger.
 */
typedef struct
{
    uint32_t magic;                /**< PD_STATUS_MAGIC                                  */
    uint32_t version;              /**< PD_STATUS_VERSION                                */
    uint32_t lib_epr;              /**< 1 if built against a USB-PD core with EPR        */
    uint32_t epr_offered;          /**< 1 if PDO 1 carries EPR Mode Capable              */
    uint32_t spr_pdo_count;
    uint32_t epr_pdo_count;
    uint32_t spr_pdo[PD_POLICY_MAX_SPR_PDO];
    uint32_t epr_pdo[PD_POLICY_MAX_EPR_PDO];
    uint32_t attach_count;
    uint32_t detach_count;
    uint32_t hard_reset_count;
    uint32_t contract_count;       /**< accepted requests that reached PS_RDY            */
    uint32_t last_rdo;
    uint32_t last_rdo_result;      /**< PdRdoResult of the last evaluated RDO            */
    uint32_t contract_mv;          /**< 0 = no explicit contract                         */
    uint32_t contract_ma;          /**< operating current of the contract                */
    uint32_t contract_position;
    uint32_t transition_ms;        /**< time the last transition took to come in range   */
    uint32_t transition_timeouts;  /**< transitions that never came in range             */
    uint32_t vbus_on_failures;     /**< attach with the regulator unable to start        */
    uint32_t fault_hard_resets;    /**< Hard Resets sent because the regulator faulted   */
    uint32_t epr_mode;             /**< 1 while in EPR mode                              */
    uint32_t epr_enter_requests;   /**< EPR_Mode (Enter) received                        */
    uint32_t epr_enter_succeeded;
    uint32_t epr_enter_failed;
    uint32_t epr_exits;
    uint32_t epr_enter_mode_replies; /**< DPM asked to accept an EPR entry          */
    uint32_t pps_position;         /**< object position of the PPS APDO, 0 = none (v2)   */
    uint32_t contract_pps;         /**< 1 while the contract is PPS                      */
    uint32_t pps_cl_ma;            /**< Current Limit of the PPS contract                */
    uint32_t pps_shutdown_resets;  /**< Hard Resets at vPpsShutdown                      */
    uint32_t ev_count;             /**< total events; ring index = ev_count % EVENTS     */
    uint32_t ev_tick[PD_STATUS_EVENTS];  /**< HAL tick (ms) of each event                */
    uint32_t ev_code[PD_STATUS_EVENTS];  /**< USBPD_NotifyEventValue_TypeDef, or
                                              0x100 | CAD event for attach/detach        */
} PdStatus;

extern volatile PdStatus pd_status;

/** iPpsCLMin in use [mA]: PD_PPS_CL_MIN_MA, lowered over SWD for bench folds. */
extern volatile uint32_t pd_pps_cl_min_ma;

/** Event codes logged in addition to USBPD notifications. */
#define PD_EV_CAD_BASE        0x100u  /* 0x100 | USBPD_CAD_EVENT */
#define PD_EV_FAULT_HARDRESET 0x200u
#define PD_EV_TRANSITION_TIMEOUT 0x201u
#define PD_EV_VBUS_ON_FAILED  0x202u
#define PD_EV_SETUP_POWER     0x203u  /* PE called USBPD_DPM_SetupNewPower */
#define PD_EV_SETUP_POWER_ERR 0x204u  /* ... and it returned an error */
#define PD_EV_POWER_NOT_READY 0x205u  /* IsPowerReady answered DISABLE */
#define PD_EV_HIGH_V_CAP      0x206u  /* Hard Reset: contract above PD_BENCH_HIGH_V_MV too long */
#define PD_EV_VBUS_LOST       0x207u  /* Hard Reset: V_out off the setpoint by PD_VBUS_LOST_PCT */
#define PD_EV_PPS_SHUTDOWN    0x208u  /* Hard Reset: V_out under vPpsShutdown in Current Limit */
#define PD_EV_DPM_WHAT_TO_DO  0x210u  /* 0x210 | IDAction: PE asked the DPM (RequestDPMWhatToDo) */
#define PD_EV_WD_REBOOT       0x220u  /* first event after a PD watchdog reboot */

/* ---------------------------------------------------------------------------
 * PD stack watchdog.
 *
 * The stack has got stuck after a Hard Reset on the bench (2026-11-30,
 * 2026-12-01).  Each later attach reached STATE_SRC_READY without sending
 * Source_Capabilities, the sink hard-reset again, and only an MCU reset
 * recovered it.  The watchdog runs only on events pd_status_event() already
 * gets, with no timer or polling, and trips on:
 *   PD_WD_REASON_READY_WITHOUT_CAPS  STATE_SRC_READY with no SRCCAP_SENT
 *                                    since the last stack start, attach or
 *                                    Hard Reset (the signature above);
 *   PD_WD_REASON_HARD_RESETS         PD_WD_HARD_RESET_LIMIT Hard Resets with
 *                                    no explicit contract between them.
 * A trip writes the record below and reboots the MCU.  It writes the record
 * only, without rebooting, while the regulator is in FAULT (a reboot would
 * clear the latch), after PD_WD_REBOOT_LIMIT reboots with no contract
 * between them (no boot loop), or while pd_wd_enable is 0.
 *
 * The record lives in the TAMP backup registers (PD_WD_ADDR).  They survive
 * a system reset and clear at power-on, and need no linker or .ioc change.
 * ------------------------------------------------------------------------- */
#define PD_WD_ADDR              (TAMP_BASE + 0x100u)   /* TAMP->BKP0R */
#define PD_WD_MAGIC             0x44575044u            /* "PDWD" */
#define PD_WD_EVENTS            16u
#define PD_WD_HARD_RESET_LIMIT  5u
#define PD_WD_REBOOT_LIMIT      3u

#define PD_WD_REASON_READY_WITHOUT_CAPS 1u
#define PD_WD_REASON_HARD_RESETS        2u

/** Watchdog record: 25 of the 32 backup registers, one word per field. */
typedef struct
{
    uint32_t magic;                   /**< PD_WD_MAGIC; 0 after power-on        */
    uint32_t trips;                   /**< detections since power-on            */
    uint32_t reboots;                 /**< MCU reboots the watchdog issued      */
    uint32_t held;                    /**< trips recorded without a reboot      */
    uint32_t reboot_pending;          /**< 1 from a reboot until the next boot  */
    uint32_t reboots_since_contract;  /**< against PD_WD_REBOOT_LIMIT           */
    uint32_t last_reason;             /**< PD_WD_REASON_*                       */
    uint32_t last_uptime_ms;          /**< HAL tick at the last trip            */
    uint32_t last_regulator_state;    /**< RegulatorState at the last trip      */
    uint32_t last_events[PD_WD_EVENTS]; /**< pd_status event codes, oldest first, 0 = none */
} PdWatchdog;

/** 1: a trip reboots the MCU; 0: record only.  Written over SWD. */
extern volatile uint32_t pd_wd_enable;

/** Build the PDO tables; call once before the PD stack runs. */
void pd_policy_init(void);

/** Copy the SPR PDOs (bytes) for USBPD_CORE_DATATYPE_SRC_PDO.  PD 2.0
 *  partners get PDO 1 without the PD 3.x-only bits. */
void pd_policy_get_spr_pdos(uint8_t *dst, uint32_t *size_bytes, bool pd2_partner);

/** Copy the EPR-only PDOs (positions 8..) for USBPD_CORE_DATATYPE_SRC_PDO_EPR. */
void pd_policy_get_epr_pdos(uint8_t *dst, uint32_t *size_bytes);

/** PDO at an object position (1..13), false if none. */
bool pd_policy_lookup(uint32_t position, uint32_t *pdo);

/** Evaluate a received RDO; on PD_RDO_ACCEPT fills *contract. */
PdRdoResult pd_policy_evaluate_rdo(uint32_t rdo, bool epr_mode, PdContract *contract);

/** True if the stage may enter EPR now (EPR enabled, regulator not faulted). */
bool pd_policy_epr_entry_allowed(void);

/** Highest voltage any PDO or the PPS APDO offers [mV]. */
uint32_t pd_policy_max_offered_mv(void);

/** Object position of the PPS APDO, 0 if none is offered. */
uint32_t pd_policy_pps_position(void);

/** Object position of the EPR AVS APDO, 0 if none is offered. */
uint32_t pd_policy_avs_position(void);

/** Regulator current limit for a fixed or AVS contract at this position and
 *  voltage [mA]: the fixed PDO's current, or min(AVS max, PDP / V); 0 if the
 *  position holds neither. */
uint32_t pd_policy_contract_ilim_ma(uint32_t position, uint32_t mv);

/** Current Limit for a PPS operating current: at least pd_pps_cl_min_ma. */
uint32_t pd_policy_pps_cl_ma(uint32_t operating_ma);

/** Append one event to the pd_status ring. */
void pd_status_event(uint32_t code);

#ifdef __cplusplus
}
#endif

#endif /* PD_POLICY_H */
