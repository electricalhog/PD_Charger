/*
 * Host test for Core/Src/unified_modulation.c: sweeps V_in, V_out and I_out
 * over the board's range and checks every plan against the physics it
 * claims, by integrating L1's current through the four intervals.
 *
 *   make -C STM32CubeIDE/final/tests/unified_modulation
 *
 * Checked per plan: intervals non-negative and summing to T, d4 >= d4_min;
 * the current returns to the valley (volt-seconds balance); the charge put
 * into the output (integrated numerically) equals I_out T; FORWARD and
 * PEAK switch all four edges on the
 * right current sign; the plan is continuous in I_out (no step at a branch
 * change); the anchor lands inside d3 with its delay.
 */
#include "unified_modulation.h"

#include <math.h>
#include <stdio.h>

static int failures = 0, checks = 0;
#define CHECK(cond, ...)                                                    \
    do {                                                                    \
        checks++;                                                           \
        if (!(cond)) {                                                      \
            failures++;                                                     \
            if (failures < 20) { printf("FAIL %s:%d: ", __FILE__, __LINE__); \
                                 printf(__VA_ARGS__); printf("\n"); }       \
        }                                                                   \
    } while (0)

static UmInput input(float vin, float vout, float iout)
{
    UmInput in = { .v_in = vin, .v_out = vout, .i_out = iout, .l = 4.7e-6f,
                   .t = 5e-6f, .i_zvs = 1.0f, .d4_min = 250e-9f };
    return in;
}

/* Integrate L1's current through the plan with v_L per interval. */
static void integrate(const UmInput *in, const UmPlan *p, float *i_end, float *q_out)
{
    const int n = 20000;
    const double dt = in->t / n;
    double i = p->i_valley, q = 0.0;
    const double e1 = p->d1, e2 = e1 + p->d2, e3 = e2 + p->d3;
    for (int k = 0; k < n; k++)
    {
        const double s = (k + 0.5) * dt;
        double v;
        bool q3 = false;
        if (s < e1)      { v = in->v_in; }
        else if (s < e2) { v = in->v_in - in->v_out; q3 = true; }
        else if (s < e3) { v = -in->v_out; q3 = true; }
        else             { v = 0.0; }
        const double i_next = i + v * dt / in->l;
        if (q3) { q += 0.5 * (i + i_next) * dt; }
        i = i_next;
    }
    *i_end = (float)i;
    *q_out = (float)q;
}

static void check_plan(const UmInput *in, const UmPlan *p)
{
    const float tol_t = 1e-10f;
    CHECK(p->d1 >= 0 && p->d2 >= -tol_t && p->d3 >= 0 && p->d4 >= in->d4_min - tol_t,
          "intervals %.1f %.1f %.1f %.1f ns at %.1f->%.1f V %.2f A",
          p->d1 * 1e9, p->d2 * 1e9, p->d3 * 1e9, p->d4 * 1e9, in->v_in, in->v_out, in->i_out);
    CHECK(fabsf(p->d1 + p->d2 + p->d3 + p->d4 - in->t) < tol_t, "sum %.3f ns",
          (p->d1 + p->d2 + p->d3 + p->d4) * 1e9);
    float i_end, q;
    integrate(in, p, &i_end, &q);
    CHECK(fabsf(i_end - p->i_valley) < 2e-3f, "valley %.4f -> %.4f A at %.1f->%.1f V %.2f A",
          p->i_valley, i_end, in->v_in, in->v_out, in->i_out);
    CHECK(fabsf(q - in->i_out * in->t) < 2e-3f * in->t, "charge %.4f vs %.4f A*T at %.1f->%.1f V",
          q / in->t, in->i_out, in->v_in, in->v_out);
    CHECK(fabsf(p->q - in->i_out * in->t) < 1e-4f * in->t, "p->q %.5f A*T", p->q / in->t);
    CHECK(fabsf(um_current_at(in, p, p->d1) - p->i_a) < 1e-3f &&
          fabsf(um_current_at(in, p, p->d1 + p->d2) - p->i_b) < 1e-3f, "um_current_at");
    if (p->branch == UM_BRANCH_FORWARD || p->branch == UM_BRANCH_PEAK)
    {
        CHECK(p->i_valley < 0 && p->i_a > 0 && p->i_b > 0, "forward ZVS signs %.2f %.2f %.2f",
              p->i_valley, p->i_a, p->i_b);
        CHECK(fminf(p->i_a, p->i_b) > in->i_zvs - 1e-4f, "plateau below the ZVS current");
    }
}

static void sweep(void)
{
    const float vins[] = { 5.0f, 9.0f, 12.0f, 15.0f, 20.0f, 24.0f, 28.0f };
    const float vouts[] = { 3.3f, 5.0f, 9.0f, 12.0f, 15.0f, 20.0f, 28.0f };
    int plans = 0, branches[4] = { 0, 0, 0, 0 };
    for (unsigned a = 0; a < sizeof vins / sizeof vins[0]; a++)
    {
        for (unsigned b = 0; b < sizeof vouts / sizeof vouts[0]; b++)
        {
            UmPlan prev = { 0 };
            bool have_prev = false;
            for (float io = -1.0f; io <= 6.0f + 1e-6f; io += 0.002f)
            {
                const UmInput in = input(vins[a], vouts[b], io);
                UmPlan p;
                if (!um_plan(&in, &p)) { have_prev = false; continue; }
                plans++;
                branches[p.branch]++;
                check_plan(&in, &p);
                if (have_prev)
                {
                    /* 2 mA step: edges move by well under 50 ns, currents by < 50 mA. */
                    CHECK(fabsf(p.d1 - prev.d1) < 50e-9f && fabsf(p.d2 - prev.d2) < 50e-9f &&
                          fabsf(p.d3 - prev.d3) < 50e-9f && fabsf(p.i_valley - prev.i_valley) < 0.05f,
                          "step at %.1f->%.1f V %.3f A (branch %u -> %u)", in.v_in, in.v_out, io,
                          prev.branch, p.branch);
                }
                prev = p;
                have_prev = true;
            }
        }
    }
    printf("plans %d: reverse %d forward %d peak %d heavy %d\n", plans, branches[0], branches[1], branches[2],
           branches[3]);
    CHECK(branches[0] > 0 && branches[1] > 0 && branches[2] > 0 && branches[3] > 0, "every branch reached");
}

/* The modelled ZVS reach (plans/scripts/zvs_bb_model.py reach) at 12 V and
 * 24 V in: the I_out where FORWARD gives way to HEAVY. */
static void reach(void)
{
    const float vouts[] = { 5.0f, 9.0f, 12.0f, 15.0f, 20.0f, 28.0f };
    for (int k = 0; k < 2; k++)
    {
        const float vin = k ? 24.0f : 12.0f;
        printf("ZVS reach at %4.1f V in:", vin);
        for (unsigned b = 0; b < sizeof vouts / sizeof vouts[0]; b++)
        {
            float io = 0.0f;
            UmPlan p;
            for (; io < 10.0f; io += 0.01f)
            {
                const UmInput in = input(vin, vouts[b], io);
                if (!um_plan(&in, &p) || p.branch == UM_BRANCH_HEAVY) { break; }
            }
            printf("  %4.1f V %.2f A", vouts[b], io);
        }
        printf("\n");
    }
}

static void anchor(void)
{
    const UmAnchorCfg c = { .sense_delay = 200e-9f, .window = 300e-9f, .i_thr_min = 0.3f,
                            .above_valley = 0.5f, .delay_min = 50e-9f };
    const float vins[] = { 12.0f, 24.0f };
    for (int k = 0; k < 2; k++)
    {
        int usable = 0, total = 0;
        for (float io = -0.5f; io < 4.0f; io += 0.05f)
        {
            const UmInput in = input(vins[k], 20.0f, io);
            UmPlan p;
            UmAnchor a;
            if (!um_plan(&in, &p)) { continue; }
            um_anchor(&in, &p, &c, &a);
            total++;
            if (a.usable)
            {
                usable++;
                /* sensed crossing + delay lands on E2 = d1 */
                const float t_true = (a.i_thr - p.i_valley) * in.l / in.v_in;
                CHECK(fabsf(t_true + c.sense_delay + a.t_delay - p.d1) < 1e-9f, "E2 %.1f vs d1 %.1f ns",
                      (t_true + c.sense_delay + a.t_delay) * 1e9, p.d1 * 1e9);
                CHECK(a.i_thr >= c.i_thr_min && a.i_thr >= p.i_valley + c.above_valley, "threshold %.2f", a.i_thr);
                CHECK(fabsf(um_current_at(&in, &p, t_true) - a.i_thr) < 2e-3f, "current at crossing");
                CHECK(a.t_timeout + a.t_delay > p.d1, "timeout before the planned E2");
            }
            else
            {
                CHECK(fabsf(a.t_timeout + a.t_delay - p.d1) < 1e-10f, "fallback E2 not at d1");
            }
        }
        printf("anchor %.0f->20 V: usable %d of %d\n", vins[k], usable, total);
    }
}

int main(void)
{
    sweep();
    reach();
    anchor();
    UmPlan p;
    UmInput bad = input(12.0f, 0.0f, 1.0f);
    CHECK(!um_plan(&bad, &p), "zero V_out accepted");
    CHECK(um_transition_s(2.5e-9f, 24.0f, 2.0f) > 29e-9f && um_transition_s(2.5e-9f, 24.0f, -1.0f) < 0,
          "transition time");
    printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
