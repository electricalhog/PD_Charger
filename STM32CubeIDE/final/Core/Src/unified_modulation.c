/**
 * unified_modulation.c — the edge law of unified_modulation.h.
 *
 * The shape is set by three numbers: the plateau's low corner p (i_a on the
 * buck side, i_b on the boost side), d2, and a lift w of the whole waveform.
 * The valley is -I + w (I the ZVS current); d1 and d3 follow from the
 * corners and the voltages.
 *
 * FORWARD (p = I, w = 0): q grows from 0 with d2.  Buck side
 * (k = (V_in - V_out) / L >= 0): i_a = p, i_b = p + k d2,
 *   q = k V_in / (2 V_out) d2^2 + p V_in / V_out d2 + q0(p),
 *   span = d1 + d2 + d3 = s0(p) + d2 V_in / V_out.
 * Boost side (k < 0): i_a = p - k d2, i_b = p,
 *   q = -k / 2 d2^2 + p d2 + q0(p),
 *   span = s0(p) + d2 V_out / V_in.
 * Both meet at k = 0, so the law is continuous through V_in = V_out.
 * s0(p) = L (p + I) (1 / V_in + 1 / V_out), q0(p) = L (p^2 - I^2) / (2 V_out)
 * (the triangle; q0(I) = 0, so REVERSE is exactly i_out < 0).
 *
 * PEAK (span = T - d4_min, w = 0): p = I + e, d2 = (room - s0(p)) / sigma.
 * d2 and the corners are linear in e, so q(e) is a quadratic, read off three
 * points; it is concave and peaks at e_top (0 when the period is already
 * full at the triangle's end, e.g. far buck).  Near the top the edges move
 * fast for little charge (de/dq -> infinity), so PEAK stops at
 * e* = 3/4 e_top, where dq/de is still a quarter of its start and 94 % of
 * the peak's extra charge is in.  Where the climb is flat from the start
 * (far boost: dq/de small at e = 0) PEAK is skipped: its edges would move
 * more than UM_PEAK_MAX_S_PER_A per amp of i_out for a few mA of reach.
 *
 * HEAVY: the e* shape lifted by w = (q - q(e*)) / (d2 + d3).
 */
#include "unified_modulation.h"

#include <math.h>

/* PEAK only where d2 moves at most this much per amp of i_out [s/A]. */
#define UM_PEAK_MAX_S_PER_A  10e-6f

typedef struct
{
    float k;      /* (V_in - V_out) / L                              */
    float sigma;  /* span per second of d2                           */
    float g;      /* charge per second of d2 per amp of p: V_in / V_out
                     on the buck side, 1 on the boost side            */
    float a;      /* the d2^2 charge term                             */
    float c;      /* s0 per amp of (p + I)                            */
} UmSide;

static UmSide um_side(const UmInput *in)
{
    UmSide s;
    s.k = (in->v_in - in->v_out) / in->l;
    s.c = in->l * (1.0f / in->v_in + 1.0f / in->v_out);
    if (s.k >= 0.0f)
    {
        s.g = in->v_in / in->v_out;
        s.a = 0.5f * s.k * s.g;
        s.sigma = s.g;
    }
    else
    {
        s.g = 1.0f;
        s.a = -0.5f * s.k;
        s.sigma = in->v_out / in->v_in;
    }
    return s;
}

/* The shape at plateau corner p and d2, valley -I (w = 0); q not set. */
static void um_shape(const UmInput *in, const UmSide *s, float p_corner, float d2, UmPlan *p)
{
    const float I = in->i_zvs;
    const float rise = s->k * d2;
    p->i_a = (rise >= 0.0f) ? p_corner : p_corner - rise;
    p->i_b = (rise >= 0.0f) ? p_corner + rise : p_corner;
    p->i_valley = -I;
    p->d1 = in->l * (p->i_a + I) / in->v_in;
    p->d2 = d2;
    p->d3 = in->l * (p->i_b + I) / in->v_out;
    p->d4 = in->t - p->d1 - d2 - p->d3;
}

/* Lift (w > 0) or lower (w < 0) the whole waveform: volt-seconds unchanged. */
static void um_lift(UmPlan *p, float w)
{
    p->i_a += w;
    p->i_b += w;
    p->i_valley += w;
}

/* PEAK: d2 at plateau lift e with the period full. */
static float um_peak_d2(const UmInput *in, const UmSide *s, float room, float e)
{
    return (room - s->c * (2.0f * in->i_zvs + e)) / s->sigma;
}

/* PEAK: the charge at lift e (the full shape, so the quadratic's three
 * points come from the same arithmetic that plans the edges). */
static float um_peak_q(const UmInput *in, const UmSide *s, float room, float e)
{
    UmPlan p;
    um_shape(in, s, in->i_zvs + e, um_peak_d2(in, s, room, e), &p);
    return um_charge_out(&p);
}

bool um_plan(const UmInput *in, UmPlan *out)
{
    if (!(in->v_in > 0.0f && in->v_out > 0.0f && in->l > 0.0f && in->t > 0.0f && in->i_zvs > 0.0f))
    {
        return false;
    }
    const float I = in->i_zvs;
    const UmSide s = um_side(in);
    const float room = in->t - in->d4_min;
    if (2.0f * I * s.c > room)
    {
        return false;   /* not even the triangle fits: I or V too low for this period */
    }
    const float q = in->i_out * in->t;
    UmPlan p;
    if (q < 0.0f)
    {
        um_shape(in, &s, I, 0.0f, &p);
        um_lift(&p, q / p.d3);
        p.branch = UM_BRANCH_REVERSE;
        p.q = um_charge_out(&p);
        *out = p;
        return true;
    }

    /* PEAK's quadratic q(e) = qa e^2 + qb e + q0 on [0, e_end] (d2 = 0 at e_end). */
    const float e_end = room / s.c - 2.0f * I;
    const float q0 = um_peak_q(in, &s, room, 0.0f);
    float qa = 0.0f, qb = 0.0f, e_star = 0.0f;
    if (e_end > 1e-6f)
    {
        const float qm = um_peak_q(in, &s, room, 0.5f * e_end);
        const float q1 = um_peak_q(in, &s, room, e_end);
        qa = 2.0f * (q1 - 2.0f * qm + q0) / (e_end * e_end);
        qb = (q1 - q0) / e_end - qa * e_end;
        /* d(d2)/d(i_out) at e* = (c / sigma) T / (qb / 4). */
        if (qb * UM_PEAK_MAX_S_PER_A >= 4.0f * s.c / s.sigma * in->t)
        {
            e_star = (qa < 0.0f) ? fminf(-0.375f * qb / qa, e_end) : e_end;   /* 3/4 of the top */
        }
    }

    if (q <= q0)
    {
        /* FORWARD: a d2^2 + b d2 = q, b = g I, solved without cancelling as a -> 0. */
        const float b = s.g * I;
        um_shape(in, &s, I, 2.0f * q / (b + sqrtf(b * b + 4.0f * s.a * q)), &p);
        p.branch = UM_BRANCH_FORWARD;
    }
    else if (q <= (qa * e_star + qb) * e_star + q0)
    {
        /* PEAK: qa e^2 + qb e = q - q0, the root on the rising side. */
        const float dq = q - q0;
        const float e = 2.0f * dq / (qb + sqrtf(fmaxf(qb * qb + 4.0f * qa * dq, 0.0f)));
        um_shape(in, &s, I + e, um_peak_d2(in, &s, room, e), &p);
        p.branch = UM_BRANCH_PEAK;
    }
    else
    {
        um_shape(in, &s, I + e_star, um_peak_d2(in, &s, room, e_star), &p);
        um_lift(&p, (q - um_charge_out(&p)) / (p.d2 + p.d3));
        p.branch = UM_BRANCH_HEAVY;
    }
    p.q = um_charge_out(&p);
    *out = p;
    return true;
}

float um_charge_out(const UmPlan *p)
{
    return 0.5f * p->d2 * (p->i_a + p->i_b) + 0.5f * p->d3 * (p->i_b + p->i_valley);
}

float um_current_at(const UmInput *in, const UmPlan *p, float s)
{
    const float e1 = p->d1, e2 = e1 + p->d2, e3 = e2 + p->d3;
    if (s <= 0.0f || s >= e3) { return p->i_valley; }
    if (s < e1) { return p->i_valley + in->v_in * s / in->l; }
    if (s < e2) { return p->i_a + (in->v_in - in->v_out) * (s - e1) / in->l; }
    return p->i_b - in->v_out * (s - e2) / in->l;
}

void um_anchor(const UmInput *in, const UmPlan *p, const UmAnchorCfg *c, UmAnchor *a)
{
    const float s3 = p->d1 + p->d2, e3 = s3 + p->d3;
    const float m3 = in->v_out / in->l;            /* d3's downslope [A/s] */
    a->t_blank = fmaxf(p->d1 + c->settle, s3 + c->edge_guard);
    /* As late as the threshold floor and the shortest delay allow: the
     * nearer the valley, the less the delay depends on the slope.  The
     * sensed current is L1's c->sense_delay earlier. */
    a->i_thr = fmaxf(c->i_thr_min, p->i_valley + m3 * (c->delay_min + c->sense_delay));
    a->t_anchor = s3 + (p->i_b - a->i_thr) / m3 + c->sense_delay;
    a->t_delay  = e3 - a->t_anchor;
    a->usable = (a->i_thr < p->i_b) && (a->t_delay >= c->delay_min) &&
                (a->t_anchor >= fmaxf(a->t_blank, s3 + c->sense_delay) + c->margin);
    if (!a->usable)
    {
        /* d3 ends at its time: the comparator blind through d3, the
         * timeout (t_anchor) one shortest delay before the end. */
        a->t_blank  = e3;
        a->t_anchor = e3 - c->delay_min;
        a->t_delay  = c->delay_min;
    }
}

float um_transition_s(float c, float v, float i)
{
    if (!(i > 0.0f) || !(v > 0.0f)) { return -1.0f; }
    return c * v / i;
}
