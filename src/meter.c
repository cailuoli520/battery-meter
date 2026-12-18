#include "meter.h"
#include <stdlib.h>

/* Delta in percentage points. Only the last completed percentage edge counts. */
static long span(const Learning *l) {
    return l->active ? l->start - l->end : 0;
}

static bool add_segment(Learning *l) {
    long d = span(l);
    if (d < MIN_SPAN || l->at_edge <= 0) return false;
    long q = (l->at_edge + 3600000) / 7200000;  /* twice uA*ms -> uAh */
    l->num = (7 * l->num + 4) / 8 + 100 * d * q;
    l->den = (7 * l->den + 4) / 8 + d * d;
    l->segments++;
    l->last_span = d;
    return true;
}

long learned_mah(const Learning *l) {
    Learning live = *l;
    add_segment(&live); /* Preview exactly one pending segment, never feed it back. */
    return live.den ? (live.num + 500 * live.den) / (1000 * live.den) : 0;
}

void finish_learning(Learning *l) {
    if (!l->active) return;
    add_segment(l);
    l->active = l->start = l->end = l->twice_uams = l->at_edge = 0;
}

/* This device reports positive discharge current. No RM or FCC in the fit. */
static void learn(Learning *l, const Sample *old, const Sample *s, int flow) {
    long dt = s->ms - old->ms;
    bool gap = dt <= 0 || dt > 2500L * sample_period(old);
    if (flow > 0 || gap || s->status == FULL || s->rsoc > 90 || s->rsoc < 0 ||
        s->rsoc > old->rsoc || ((s->fields ^ old->fields) & RSOC) ||
        !(s->fields & (AVG|AMP)) || !(old->fields & (AVG|AMP))) {
        finish_learning(l);
        return;
    }
    if (!l->active) {
        if (flow < 0 && s->rsoc < old->rsoc && s->rsoc > 10) {
            l->active = 1;
            l->start = l->end = s->rsoc;
        }
        return;
    }
    long i0 = old->fields & AVG ? old->avg : old->i;
    long i1 = s->fields & AVG ? s->avg : s->i;
    l->twice_uams += (i0 + i1) * dt;
    if (s->rsoc < l->end) {
        l->end = s->rsoc;
        l->at_edge = l->twice_uams;
    }
    if (s->rsoc <= 10) finish_learning(l);
}

void account(Meter *m, const Sample *s) {
    const Sample *old = &m->last;
    long dq = (old->fields & s->fields & CC) ? s->cc - old->cc : 0;
    int flow = (dq > 0) - (dq < 0);
    m->net = flow;
    int trend = flow;
    if (!trend && !(old->fields & s->fields & CC)) {
        long current = s->fields & AVG ? s->avg : s->i;
        trend = (current < 0) - (current > 0);
    }
    if (old->fields) learn(&m->learn, old, s, trend);
    if (old->fields && old->ms > 0 && s->ms > old->ms &&
        old->status != CHARGING && old->status != FULL &&
        s->status != CHARGING && s->status != FULL) {
        long dt = s->ms - old->ms;
        long dmono = s->mono_ms >= old->mono_ms ? s->mono_ms - old->mono_ms : dt;
        long dsleep = dt > dmono ? dt - dmono : 0;
        if (old->blank || dsleep > 0) {
            m->boot_off_ms += dt;
            m->boot_sleep_ms += dsleep;
            if (flow < 0) m->boot_off_uah += labs(dq);
        }
    }
    if (flow) {
        long q = labs(dq);
        long v = (old->fields & s->fields & VOLT) ? (old->v + s->v) / 2 : s->v;
        long e = (q * v + 500000) / 1000000;  /* uWh */
        if (flow > 0) {
            m->boot_in += q;   m->total_in += q;
            m->boot_in_uwh += e;   m->total_in_uwh += e;
        } else {
            m->boot_out += q;  m->total_out += q;
            m->boot_out_uwh += e;  m->total_out_uwh += e;
        }
        Session *a = &m->session;
        if (a->dir != flow) {
            if (a->dir) m->previous = *a;
            *a = (Session){ .dir = flow, .start_cap = old->cap };
        }
        a->uah += q;
        a->uwh += e;
    }
    if (m->session.dir) m->session.end_cap = s->cap;
    m->last = *s;
    m->samples++;
}
