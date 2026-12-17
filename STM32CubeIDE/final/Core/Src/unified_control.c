/**
 * unified_control.c — the unified modulation on the HRTIM (unified_control.h).
 *
 * Runs from flash (CCM SRAM is full); called from the PID ISR at 20 kHz.
 */
#include "unified_control.h"

#include <math.h>

#include "main.h"
#include "regulator_config.h"

/* E1, the first edge, this long after the period start: compares under
 * BUCK_CCM_MIN_COMPARE never match. */
#define UC_BASE_NS        100.0f
#define UC_MIN_COMPARE    0x60u

/* ---- Tunables ---- */
volatile uint8_t  uc_enable           = 0u;
volatile float    uc_i_zvs_a          = 1.0f;
volatile uint16_t uc_d4_min_ns        = 250u;
volatile uint16_t uc_i_fwd_max_ma     = 6000u;
volatile uint16_t uc_i_rev_max_ma     = 1000u;
volatile float    uc_c_sw1_nf         = 2.5f;
volatile float    uc_c_sw2_nf         = 2.6f;
volatile uint16_t uc_dt_min_ns        = 12u;
volatile uint16_t uc_dt_max_ns        = 60u;
volatile uint16_t uc_dt_fixed_ns      = 0u;
volatile uint16_t uc_dt_permille      = 1000u;
volatile uint16_t uc_peak_protect_ma  = 12000u;
volatile int16_t  uc_i_open_ma        = 0;
volatile float    uc_loop_fc_hz       = 1000.0f;
volatile float    uc_c_out_uf         = 80.0f;

/* ---- Telemetry ---- */
volatile uint8_t  uc_active    = 0u;
volatile uint8_t  uc_branch    = 0u;
volatile int16_t  uc_valley_ma = 0, uc_ia_ma = 0, uc_ib_ma = 0;
volatile uint16_t uc_d_ns[4]   = { 0u, 0u, 0u, 0u };
volatile uint16_t uc_dt_ns[4]  = { 0u, 0u, 0u, 0u };
volatile uint32_t uc_ticks = 0u, uc_plan_fails = 0u, uc_entries = 0u, uc_exits = 0u;

/* ---- The program uc_enter() replaced ---- */
typedef struct
{
    uint32_t set1, rst1, set2, rst2, cmp[4], per, eef1;
} UcTimerSave;
static UcTimerSave saved_a, saved_b;

/** One edge's dead time [s]: the node (capacitance c_nf) swings v on the
 *  current i, which must flow the way the node moves (sign > 0). */
static float uc_dead_time(float c_nf, float v, float i_signed)
{
    const float lo = (float)uc_dt_min_ns * 1e-9f, hi = (float)uc_dt_max_ns * 1e-9f;
    if (uc_dt_fixed_ns != 0u) { return (float)uc_dt_fixed_ns * 1e-9f; }
    const float t = um_transition_s(c_nf * 1e-9f, v, i_signed);
    if (t < 0.0f) { return lo; }                     /* hard edge: as short as allowed */
    const float dt = t * (float)uc_dt_permille * 1e-3f;
    return (dt < lo) ? lo : (dt > hi) ? hi : dt;
}

static uint32_t uc_ticks_of(float s, float ticks_per_s)
{
    return (uint32_t)(s * ticks_per_s + 0.5f);
}

bool uc_plan(float v_in, float v_out, float i_out_a, uint32_t per_ticks, float t_s, UcEdges *e)
{
    const float base = UC_BASE_NS * 1e-9f;
    const float min_cmp_s = (float)UC_MIN_COMPARE * t_s / (float)per_ticks;
    float d4_min = (float)uc_d4_min_ns * 1e-9f;
    /* Q4 back on (E4 + dt4) before the period ends, and a gap to E1 */
    const float d4_floor = base + (float)uc_dt_max_ns * 1e-9f + 2.0f * min_cmp_s;
    if (d4_min < d4_floor) { d4_min = d4_floor; }
    const UmInput in = { .v_in = v_in, .v_out = v_out, .i_out = i_out_a, .l = (float)INDUCTOR_VALUE_NH * 1e-9f,
                         .t = t_s, .i_zvs = uc_i_zvs_a, .d4_min = d4_min };
    UmPlan p;
    if (!um_plan(&in, &p))
    {
        uc_plan_fails++;
        return false;
    }
    /* SW1 rises on -valley, SW2 rises on i_a, SW1 falls on i_b, SW2 falls on -valley */
    const float dt1 = uc_dead_time(uc_c_sw1_nf, v_in,  -p.i_valley);
    const float dt2 = uc_dead_time(uc_c_sw2_nf, v_out,  p.i_a);
    const float dt3 = uc_dead_time(uc_c_sw1_nf, v_in,   p.i_b);
    const float dt4 = uc_dead_time(uc_c_sw2_nf, v_out, -p.i_valley);

    const float k = (float)per_ticks / t_s;
    const uint32_t e1 = uc_ticks_of(base, k);
    const uint32_t e2 = uc_ticks_of(base + p.d1, k);
    const uint32_t e3 = uc_ticks_of(base + p.d1 + p.d2, k);
    const uint32_t e4 = uc_ticks_of(base + p.d1 + p.d2 + p.d3, k);
    const uint32_t t1 = uc_ticks_of(dt1, k), t2 = uc_ticks_of(dt2, k);
    const uint32_t t3 = uc_ticks_of(dt3, k), t4 = uc_ticks_of(dt4, k);
    if (e4 + t4 + UC_MIN_COMPARE > per_ticks || e3 <= e1 + t1 || e4 <= e2 + t2)
    {
        uc_plan_fails++;
        return false;   /* never with d4_floor; a guard against a wrong period */
    }
    e->a_cmp[0] = e1;  e->a_cmp[1] = e1 + t1;  e->a_cmp[2] = e3;  e->a_cmp[3] = e3 + t3;
    e->b_cmp[0] = e2;  e->b_cmp[1] = e2 + t2;  e->b_cmp[2] = e4;  e->b_cmp[3] = e4 + t4;
    /* quiet stretches: between one edge's settling and the next edge */
    e->iv_s[0] = e1 + t1;  e->iv_e[0] = e2;           /* d1  Q1 + Q4 */
    e->iv_s[1] = e2 + t2;  e->iv_e[1] = e3;           /* d2  Q1 + Q3 */
    e->iv_s[2] = e3 + t3;  e->iv_e[2] = e4;           /* d3  Q2 + Q3 */
    e->iv_s[3] = e4 + t4;  e->iv_e[3] = per_ticks;    /* d4  Q2 + Q4 (to the period end) */

    uc_branch    = p.branch;
    uc_valley_ma = (int16_t)(p.i_valley * 1e3f);
    uc_ia_ma     = (int16_t)(p.i_a * 1e3f);
    uc_ib_ma     = (int16_t)(p.i_b * 1e3f);
    uc_d_ns[0] = (uint16_t)(p.d1 * 1e9f);  uc_d_ns[1] = (uint16_t)(p.d2 * 1e9f);
    uc_d_ns[2] = (uint16_t)(p.d3 * 1e9f);  uc_d_ns[3] = (uint16_t)(p.d4 * 1e9f);
    uc_dt_ns[0] = (uint16_t)(dt1 * 1e9f);  uc_dt_ns[1] = (uint16_t)(dt2 * 1e9f);
    uc_dt_ns[2] = (uint16_t)(dt3 * 1e9f);  uc_dt_ns[3] = (uint16_t)(dt4 * 1e9f);
    return true;
}

static void uc_save(HRTIM_Timerx_TypeDef *t, UcTimerSave *s)
{
    s->set1 = t->SETx1R;  s->rst1 = t->RSTx1R;  s->set2 = t->SETx2R;  s->rst2 = t->RSTx2R;
    s->cmp[0] = t->CMP1xR;  s->cmp[1] = t->CMP2xR;  s->cmp[2] = t->CMP3xR;  s->cmp[3] = t->CMP4xR;
    s->per = t->PERxR;
    s->eef1 = t->EEFxR1;
}

static void uc_restore(HRTIM_Timerx_TypeDef *t, const UcTimerSave *s)
{
    t->SETx1R = s->set1;  t->RSTx1R = s->rst1;  t->SETx2R = s->set2;  t->RSTx2R = s->rst2;
    t->CMP1xR = s->cmp[0];  t->CMP2xR = s->cmp[1];  t->CMP3xR = s->cmp[2];  t->CMP4xR = s->cmp[3];
    t->PERxR = s->per;
    t->EEFxR1 = s->eef1;
}

void uc_write(const UcEdges *e)
{
    HRTIM_Timerx_TypeDef *ta = &HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_A];
    HRTIM_Timerx_TypeDef *tb = &HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_B];
    ta->CMP1xR = e->a_cmp[0];  ta->CMP2xR = e->a_cmp[1];  ta->CMP3xR = e->a_cmp[2];  ta->CMP4xR = e->a_cmp[3];
    tb->CMP1xR = e->b_cmp[0];  tb->CMP2xR = e->b_cmp[1];  tb->CMP3xR = e->b_cmp[2];  tb->CMP4xR = e->b_cmp[3];
    /* the peak protection follows its knob */
    const uint32_t rst1 = HRTIM_RST1R_CMP3 | (uc_peak_protect_ma != 0u ? HRTIM_RST1R_EXTVNT4 : 0u);
    if (ta->RSTx1R != rst1) { ta->RSTx1R = rst1; }
}

void uc_enter(const UcEdges *e)
{
    HRTIM_Timerx_TypeDef *ta = &HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_A];
    HRTIM_Timerx_TypeDef *tb = &HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_B];
    HRTIM1->sCommonRegs.ODISR = HRTIM_OUTPUT_TA1 | HRTIM_OUTPUT_TA2 | HRTIM_OUTPUT_TB1 | HRTIM_OUTPUT_TB2;
    uc_save(ta, &saved_a);
    uc_save(tb, &saved_b);
    ta->OUTxR &= ~HRTIM_OUTR_DTEN;
    tb->OUTxR &= ~HRTIM_OUTR_DTEN;
    ta->SETx1R = HRTIM_SET1R_CMP2;   /* Q1 on  E1 + dt1 */
    ta->RSTx2R = HRTIM_RST2R_CMP1;   /* Q2 off E1       */
    ta->SETx2R = HRTIM_SET2R_CMP4;   /* Q2 on  E3 + dt3 */
    tb->SETx1R = HRTIM_SET1R_CMP2;   /* Q3 on  E2 + dt2 */
    tb->RSTx1R = HRTIM_RST1R_CMP3;   /* Q3 off E4       */
    tb->RSTx2R = HRTIM_RST2R_CMP1;   /* Q4 off E2       */
    tb->SETx2R = HRTIM_SET2R_CMP4;   /* Q4 on  E4 + dt4 */
    tb->PERxR  = ta->PERxR;
    /* EEV4 (the peak protection on TA1) blanked from the period start to E1 */
    ta->EEFxR1 = (ta->EEFxR1 & ~HRTIM_EEFR1_EE4FLTR_Msk) | (1u << HRTIM_EEFR1_EE4FLTR_Pos);
    uc_write(e);
    uc_active = 1u;
    uc_entries++;
}

void uc_leave(void)
{
    if (!uc_active) { return; }
    HRTIM1->sCommonRegs.ODISR = HRTIM_OUTPUT_TA1 | HRTIM_OUTPUT_TA2 | HRTIM_OUTPUT_TB1 | HRTIM_OUTPUT_TB2;
    uc_restore(&HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_A], &saved_a);
    uc_restore(&HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_B], &saved_b);
    uc_active = 0u;
    uc_exits++;
}
