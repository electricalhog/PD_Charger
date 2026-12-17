/**
 * unified_control.c — the unified modulation on the HRTIM (unified_control.h).
 *
 * Runs from flash (CCM SRAM is full); called from the PID ISR at 20 kHz.
 */
#include "unified_control.h"

#include <math.h>

#include "main.h"
#include "regulator_config.h"
#include "buck_ccm.h"   /* BUCK_CCM_TICKS_PER_US */

/* E1, the first edge, this long after the period start: compares under
 * BUCK_CCM_MIN_COMPARE never match. */
#define UC_BASE_NS        100.0f
#define UC_MIN_COMPARE    0x60u

/* ---- Tunables ---- */
volatile uint8_t  uc_enable           = 0u;
volatile float    uc_i_zvs_a          = 1.0f;
volatile uint16_t uc_d4_min_ns        = 250u;
volatile uint16_t uc_i_fwd_max_ma     = 6000u;
volatile uint16_t uc_i_rev_max_ma     = 300u;
volatile float    uc_c_sw1_nf         = 2.5f;
volatile float    uc_c_sw2_nf         = 2.6f;
volatile uint16_t uc_dt_min_ns        = 12u;
volatile uint16_t uc_dt_max_ns        = 60u;
volatile uint16_t uc_dt_fixed_ns      = 0u;
volatile uint16_t uc_dt_permille      = 1000u;
volatile uint16_t uc_peak_protect_ma  = 12000u;
volatile uint8_t  uc_anchor_enable    = 0u;
volatile float    uc_valley_slew_a    = 1.0f;
volatile uint16_t uc_sense_delay_ns   = 200u;
volatile uint16_t uc_anchor_window_ns = 300u;
volatile uint16_t uc_anchor_min_ma    = 300u;
volatile uint16_t uc_anchor_above_valley_ma = 500u;
volatile uint16_t uc_anchor_delay_min_ns    = 50u;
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
volatile uint32_t uc_anchor_hits = 0u, uc_anchor_misses = 0u, uc_anchor_off = 0u;
volatile int16_t  uc_anchor_err_ns = 0;
volatile uint16_t uc_thr_ma = 0u;
volatile float    uc_valley_est_a = 0.0f;
volatile int16_t  uc_d1_extra_ns = 0;

/* ---- The program uc_enter() replaced ---- */
typedef struct
{
    uint32_t set1, rst1, set2, rst2, cmp[4], per, eef1, cr, cpt1, cpt2;
} UcTimerSave;
static UcTimerSave saved_a, saved_b;
static uint32_t saved_eecr1;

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

bool uc_plan(float v_in, float v_out, float i_out_a, uint32_t per_ticks, float t_s, float t_tick_s, UcEdges *e)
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

    /* E2 from the anchor (or its timeout), relative to E1 */
    const UmAnchorCfg ac = {
        .sense_delay = (float)uc_sense_delay_ns * 1e-9f, .window = (float)uc_anchor_window_ns * 1e-9f,
        .i_thr_min = (float)uc_anchor_min_ma * 1e-3f, .above_valley = (float)uc_anchor_above_valley_ma * 1e-3f,
        .delay_min = (float)uc_anchor_delay_min_ns * 1e-9f,
    };
    UmAnchor an;
    um_anchor(&in, &p, &ac, &an);
    const bool anchored = an.usable && uc_anchor_enable;
    if (!anchored)
    {
        an.t_timeout = p.d1 - ac.delay_min;   /* E2 where planned; COMP1 at the peak limit */
        an.t_delay   = ac.delay_min;
    }

    /* Timed edges balance volt-seconds, so L1's valley stays where it was
     * whatever the plan says: a new valley (a branch lift, a new I) is
     * reached by unbalancing d1 over this tick's periods, from the model's
     * estimate of where the valley is.  With the anchor, the anchor does it. */
    float d1_extra = 0.0f;
    if (!anchored)
    {
        float dv = p.i_valley - uc_valley_est_a;
        const float lim = uc_valley_slew_a;
        if (dv >  lim) { dv =  lim; }
        if (dv < -lim) { dv = -lim; }
        float n = t_tick_s / t_s;
        if (n < 1.0f) { n = 1.0f; }
        d1_extra = dv / n * in.l / v_in;
        /* d4 pays for a longer d1: never under its floor */
        if (d1_extra > p.d4 - d4_min) { d1_extra = p.d4 - d4_min; dv = d1_extra * v_in / in.l * n; }
        uc_valley_est_a += dv;
        an.t_timeout += d1_extra;
    }
    else
    {
        uc_valley_est_a = p.i_valley;
    }
    uc_d1_extra_ns = (int16_t)(d1_extra * 1e9f);

    const float k = (float)per_ticks / t_s;
    const uint32_t e1 = uc_ticks_of(base, k);
    const float d1 = p.d1 + d1_extra;
    const uint32_t e2 = uc_ticks_of(base + d1, k);
    const uint32_t e3 = uc_ticks_of(base + d1 + p.d2, k);
    const uint32_t e4 = uc_ticks_of(base + d1 + p.d2 + p.d3, k);
    const uint32_t t1 = uc_ticks_of(dt1, k), t2 = uc_ticks_of(dt2, k);
    const uint32_t t3 = uc_ticks_of(dt3, k), t4 = uc_ticks_of(dt4, k);
    uint32_t to = uc_ticks_of(base + an.t_timeout, k);
    uint32_t dl = uc_ticks_of(an.t_delay, k);
    if (dl < UC_MIN_COMPARE) { dl = UC_MIN_COMPARE; }
    if (to < e1 + t1) { to = e1 + t1; }                  /* not before Q1 is on */
    if (to + dl + t2 + UC_MIN_COMPARE > e4) { to = e4 - dl - t2 - UC_MIN_COMPARE; }   /* Q3 on before it goes off */
    if (e4 + t4 + UC_MIN_COMPARE > per_ticks || e3 <= e1 + t1 || e4 <= e2 + t2 || to <= e1)
    {
        uc_plan_fails++;
        return false;   /* never with d4_floor; a guard against a wrong period */
    }
    e->a_cmp[0] = e1;  e->a_cmp[1] = e1 + t1;  e->a_cmp[2] = e3;  e->a_cmp[3] = e3 + t3;
    e->b_cmp[0] = to;  e->b_cmp[1] = dl;       e->b_cmp[2] = e4;  e->b_cmp[3] = dl + t2;
    e->d_cmp3   = e4 + t4;
    e->thr_a    = anchored ? an.i_thr : (float)uc_peak_protect_ma * 1e-3f;
    e->anchored = anchored;
    e->cross    = anchored ? (to - uc_ticks_of(ac.window, k)) : 0u;
    /* quiet stretches: between one edge's settling and the next edge */
    e->iv_s[0] = e1 + t1;  e->iv_e[0] = e2;           /* d1  Q1 + Q4 */
    e->iv_s[1] = e2 + t2;  e->iv_e[1] = e3;           /* d2  Q1 + Q3 */
    e->iv_s[2] = e3 + t3;  e->iv_e[2] = e4;           /* d3  Q2 + Q3 */
    e->iv_s[3] = e4 + t4;  e->iv_e[3] = per_ticks;    /* d4  Q2 + Q4 (to the period end) */
    if (e->iv_e[1] < e->iv_s[1]) { e->iv_e[1] = e->iv_s[1]; }   /* d2 ~ 0 */
    uc_thr_ma = (uint16_t)(e->thr_a * 1e3f);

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
    s->cr = t->TIMxCR;  s->cpt1 = t->CPT1xCR;  s->cpt2 = t->CPT2xCR;
}

static void uc_restore(HRTIM_Timerx_TypeDef *t, const UcTimerSave *s)
{
    t->SETx1R = s->set1;  t->RSTx1R = s->rst1;  t->SETx2R = s->set2;  t->RSTx2R = s->rst2;
    t->CMP1xR = s->cmp[0];  t->CMP2xR = s->cmp[1];  t->CMP3xR = s->cmp[2];  t->CMP4xR = s->cmp[3];
    t->PERxR = s->per;
    t->EEFxR1 = s->eef1;
    t->CPT1xCR = s->cpt1;  t->CPT2xCR = s->cpt2;
    /* DELCMPx through 00 to re-arm the auto-delay logic (RM0440 28.3.4) */
    t->TIMxCR = s->cr & ~(HRTIM_TIMCR_DELCMP2_Msk | HRTIM_TIMCR_DELCMP4_Msk);
    t->TIMxCR = s->cr;
}

void uc_write(const UcEdges *e)
{
    HRTIM_Timerx_TypeDef *ta = &HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_A];
    HRTIM_Timerx_TypeDef *tb = &HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_B];
    ta->CMP1xR = e->a_cmp[0];  ta->CMP2xR = e->a_cmp[1];  ta->CMP3xR = e->a_cmp[2];  ta->CMP4xR = e->a_cmp[3];
    tb->CMP1xR = e->b_cmp[0];  tb->CMP2xR = e->b_cmp[1];  tb->CMP3xR = e->b_cmp[2];  tb->CMP4xR = e->b_cmp[3];
    HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_D].CMP3xR = e->d_cmp3;
}

void uc_anchor_poll(const UcEdges *last)
{
    HRTIM_Timerx_TypeDef *tb = &HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_B];
    if (!last->anchored) { uc_anchor_off++; return; }
    if (tb->TIMxISR & HRTIM_TIMISR_CPT1)
    {
        const int32_t cpt = (int32_t)(tb->CPT1xR & 0xFFFFu);
        tb->TIMxICR = HRTIM_TIMICR_CPT1C;
        uc_anchor_hits++;
        uc_anchor_err_ns = (int16_t)(((cpt - (int32_t)last->cross) * 1000) / (int32_t)BUCK_CCM_TICKS_PER_US);
    }
    else
    {
        uc_anchor_misses++;
    }
}

void uc_enter(const UcEdges *e)
{
    HRTIM_Timerx_TypeDef *ta = &HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_A];
    HRTIM_Timerx_TypeDef *tb = &HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_B];
    HRTIM1->sCommonRegs.ODISR = HRTIM_OUTPUT_TA1 | HRTIM_OUTPUT_TA2 | HRTIM_OUTPUT_TB1 | HRTIM_OUTPUT_TB2;
    uc_save(ta, &saved_a);
    uc_save(tb, &saved_b);
    saved_eecr1 = HRTIM1->sCommonRegs.EECR1;
    ta->OUTxR &= ~HRTIM_OUTR_DTEN;   /* already clear in this build (SYNC_RECT_ENABLED 0) */
    tb->OUTxR &= ~HRTIM_OUTR_DTEN;
    ta->SETx1R = HRTIM_SET1R_CMP2;   /* Q1 on  E1 + dt1 */
    ta->RSTx1R = HRTIM_RST1R_CMP3;   /* Q1 off E3       */
    ta->RSTx2R = HRTIM_RST2R_CMP1;   /* Q2 off E1       */
    ta->SETx2R = HRTIM_SET2R_CMP4;   /* Q2 on  E3 + dt3 */
    tb->RSTx2R = HRTIM_RST2R_CMP2;   /* Q4 off E2 = crossing (or timeout) + D        */
    tb->SETx1R = HRTIM_SET1R_CMP4;   /* Q3 on  E2 + dt2                              */
    tb->RSTx1R = HRTIM_RST1R_CMP3;   /* Q3 off E4                                    */
    tb->SETx2R = HRTIM_SET2R_TIMEVNT5;   /* Q4 on  E4 + dt4 (Timer D CMP3)           */
    tb->PERxR  = ta->PERxR;
    /* captures of COMP1's rising edge, both auto-delayed compares timing out at CMP1 */
    tb->EEFxR1  &= ~HRTIM_EEFR1_EE4FLTR_Msk;
    tb->CPT1xCR  = HRTIM_CPT1CR_EXEV4CPT;
    tb->CPT2xCR  = HRTIM_CPT2CR_EXEV4CPT;
    tb->TIMxCR   = (tb->TIMxCR & ~(HRTIM_TIMCR_DELCMP2_Msk | HRTIM_TIMCR_DELCMP4_Msk)) |
                   (2u << HRTIM_TIMCR_DELCMP2_Pos) | (2u << HRTIM_TIMCR_DELCMP4_Pos);
    HRTIM1->sCommonRegs.EECR1 = (saved_eecr1 & ~HRTIM_EECR1_EE4SNS_Msk) | (1u << HRTIM_EECR1_EE4SNS_Pos);
    uc_write(e);
    uc_active = 1u;
    uc_entries++;
}

void uc_leave(void)
{
    if (!uc_active) { return; }
    HRTIM1->sCommonRegs.ODISR = HRTIM_OUTPUT_TA1 | HRTIM_OUTPUT_TA2 | HRTIM_OUTPUT_TB1 | HRTIM_OUTPUT_TB2;
    HRTIM1->sCommonRegs.EECR1 = saved_eecr1;
    uc_restore(&HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_A], &saved_a);
    uc_restore(&HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_B], &saved_b);
    HRTIM1->sTimerxRegs[HRTIM_TIMERINDEX_TIMER_D].CMP3xR = HRTIM_CMP_PARKED;
    uc_active = 0u;
    uc_exits++;
}
