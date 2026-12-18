#include "meter.h"
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* Names shared with v1 keep cumulative charge and shutdown history on upgrade. */
typedef struct { const char *key; size_t at; } Key;
#define K(a) { #a, offsetof(Meter, a) }
#define N(name, a) { #name, offsetof(Meter, a) }
static const Key keys[] = {
    K(boot_in), K(boot_out), K(total_in), K(total_out),
    K(total_in_uwh), K(total_out_uwh), K(boot_in_uwh), K(boot_out_uwh),
    K(boot_off_ms), K(boot_sleep_ms), K(boot_off_uah),
    K(fcc), K(design), K(net), K(samples), K(cpu_ms),
    N(last_cc,last.cc), N(last_v,last.v), N(last_i,last.i), N(last_t,last.t),
    N(last_cap,last.cap), N(last_rsoc,last.rsoc), N(last_status,last.status),
    N(last_wall,last.wall), N(last_blank,last.blank), K(last.ms), K(last.mono_ms), K(last.fields), K(last.avg),
    K(shut_n), N(shut_wall,shut.wall), N(shut_v,shut.v), N(shut_cap,shut.cap),
    N(shut_rsoc,shut.rsoc), N(shut_i,shut.i), N(shut_cc,shut.cc), N(shut_status,shut.status),
    K(session.dir), K(session.start_cap), K(session.end_cap), K(session.uah), K(session.uwh),
    K(previous.dir), K(previous.start_cap), K(previous.end_cap), K(previous.uah), K(previous.uwh),
    K(learn.num), K(learn.den), K(learn.segments), K(learn.last_span), K(learn.active),
    K(learn.start), K(learn.end), K(learn.twice_uams), K(learn.at_edge)
};
#undef K
#undef N

static FILE *history;
static const char snap[] = ".last_snapshot";
static void stamp(char *buf, long wall, const char *fmt) {
    time_t t = wall;
    struct tm local;
    localtime_r(&t, &local);
    strftime(buf, 32, fmt, &local);
}

static void replace(FILE *f, const char *tmp, const char *dest) {
    int bad = ferror(f);
    if (fclose(f) == 0 && !bad) rename(tmp, dest);
}

void save_meter(const Meter *m) {
    if (history) fflush(history);
    FILE *f = fopen("state.tmp", "w");
    if (!f) return;
    fprintf(f, "version=3\nboot_id=%s\n", m->boot_id);
    for (size_t j = 0; j < sizeof(keys)/sizeof(keys[0]); j++) {
        long v = *(const long *)((const char *)m + keys[j].at);
        fprintf(f, "%s=%ld\n", keys[j].key, v);
    }
    fprintf(f, "learned_mah=%ld\n", learned_mah(&m->learn));
    replace(f, "state.tmp", "state");
}

static void restore(Meter *m) {
    FILE *f = fopen("state", "r");
    if (!f) return;
    char buf[160];
    int version = 0;
    while (fgets(buf, sizeof(buf), f)) {
        char *value = strchr(buf, '=');
        if (!value) continue;
        *value++ = 0;
        value[strcspn(value, "\r\n")] = 0;
        if (!strcmp(buf, "version")) { version = atoi(value); continue; }
        long v = strtol(value, NULL, 10);
        if (!strcmp(buf, "boot_id")) snprintf(m->boot_id, sizeof(m->boot_id), "%s", value);
        else if (!strcmp(buf, "total_in_wh")) m->total_in_uwh = v * 1000;
        else if (!strcmp(buf, "total_out_wh")) m->total_out_uwh = v * 1000;
        else if (!strcmp(buf, "boot_in_wh")) m->boot_in_uwh = v * 1000;
        else if (!strcmp(buf, "boot_out_wh")) m->boot_out_uwh = v * 1000;
        else for (size_t j = 0; j < sizeof(keys)/sizeof(keys[0]); j++) {
            if (!strcmp(buf, keys[j].key)) {
                *(long *)((char *)m + keys[j].at) = v;
                break;
            }
        }
    }
    fclose(f);
    /* v1 state is uAh; buggy v2 stored raw mAh as uAh in session/boot/last. */
    if (version == 2) {
        m->boot_in *= 1000; m->boot_out *= 1000;
        m->session.uah *= 1000; m->session.uwh *= 1000;
        m->previous.uah *= 1000; m->previous.uwh *= 1000;
        m->last.cc *= 1000;
        m->shut.cc *= 1000;
    }
}

void low_snapshot(const Meter *m, bool was_low) {
    const Sample *s = &m->last;
    if (!low(s)) {
        if (was_low && s->v >= CRITICAL_UV) unlink(snap);
        return;
    }
    FILE *f = fopen(".last_snapshot.tmp", "w");
    if (!f) return;
    fprintf(f, "%ld %ld %ld %ld %ld %ld %ld 1\n", s->wall, s->v, s->cc,
            s->i, s->cap, s->rsoc, s->status);
    replace(f, ".last_snapshot.tmp", snap);
}

static void record_shutdown(Meter *m) {
    FILE *f = fopen(snap, "r");
    if (!f) return;
    Sample s = {0};
    long unit = 0;
    int count = fscanf(f, "%ld%ld%ld%ld%ld%ld%ld%ld", &s.wall, &s.v, &s.cc,
                       &s.i, &s.cap, &s.rsoc, &s.status, &unit);
    fclose(f);
    if (count < 7 || s.wall == m->shut.wall) return;
    if (count == 7 && s.cc > 0 && m->fcc > 0 && s.cc * 1000 <= m->fcc) s.cc *= 1000;
    m->shut = s;
    m->shut_n++;
    char when[32];
    stamp(when, s.wall, "%m-%d %H:%M:%S");
    long cv = s.v / 10000;
    f = fopen("shutdown_voltage.log", "a");
    if (f) {
        fprintf(f, "%s v=%ld.%02ldV cap=%ld%% rsoc=%ld%% cc=%ldmAh i=%ldmA\n",
                when, cv/100, cv%100, s.cap, s.rsoc, s.cc/1000, s.i/1000);
        fclose(f);
    }
    f = fopen("shutdown_voltage", "w");
    if (f) {
        fprintf(f, "%ld %s %ld.%02ld %ld %ld\n", m->shut_n, when, cv/100, cv%100, s.cap, s.rsoc);
        fclose(f);
    }
    unlink(snap);
}

void load_meter(Meter *m, bool writer) {
    restore(m);
    FILE *f = fopen("/proc/sys/kernel/random/boot_id", "r");
    char boot[48] = {0};
    if (f) {
        if (fgets(boot, sizeof(boot), f)) boot[strcspn(boot, "\r\n")] = 0;
        fclose(f);
    }
    if (!boot[0] || strcmp(boot, m->boot_id)) {
        if (writer && boot[0] && m->boot_id[0]) record_shutdown(m);
        finish_learning(&m->learn);
        m->boot_in = m->boot_out = m->boot_in_uwh = m->boot_out_uwh = 0;
        m->boot_off_ms = m->boot_sleep_ms = m->boot_off_uah = 0;
        m->samples = m->cpu_ms = 0;
        m->last = (Sample){0};
        if (m->session.dir) m->previous = m->session;
        m->session = (Session){0};
        strcpy(m->boot_id, boot);
    }
    read_ratings(m);
}

void log_change(const Meter *m) {
    const Sample *s = &m->last;
    if (!history) {
        history = fopen("history.log", "a");
        if (!history) return;
        fseek(history, 0, SEEK_END);
    }
    char when[32];
    stamp(when, s->wall, "%Y-%m-%d %H:%M:%S");
    fprintf(history, "%s soc=%ld rsoc=%ld rm=%ld fcc=%ld v=%ld i=%ld t=%ld st=%s net=%ld\n",
            when, s->cap, s->rsoc, s->cc/1000, m->fcc/1000, s->v/1000, s->i/1000,
            s->t, status_name(s->status), m->net);
    if (ftell(history) >= 512 * 1024) {
        fclose(history);
        history = NULL;
        rename("history.log", "history.log.old");
    }
}

static void print_session(const char *prefix, const Session *a) {
    if (a->dir) printf("%s%s  %ld → %ld%%   %ld mAh  %ld mWh\n", prefix,
                      a->dir > 0 ? "充电" : "放电", a->start_cap, a->end_cap,
                      a->uah/1000, a->uwh/1000);
}

void report(const Meter *m, bool verbose) {
    const Sample *s = &m->last;
    const Learning *l = &m->learn;
    char when[32];
    stamp(when, s->wall, "%m-%d %H:%M:%S");
    printf("电池计量  %s\n", when);
    const char *mode = m->net < 0 ? (s->status == CHARGING ? "充电中净放电" : "净放电") :
                       m->net > 0 ? "净充电" : s->status == FULL ? "已充满" :
                       s->status == CHARGING ? "充电中" : s->status == DISCHARGING ? "放电中" : "电量持平";
    printf("%s", mode);
    if (s->fields & LEVEL) printf("  %ld%%", s->cap);
    if (s->fields & VOLT) printf("  %ld.%03ld V", s->v/1000000, s->v/1000%1000);
    if (s->fields & TEMP) printf("  %s%ld.%ld°C", s->t<0 ? "-" : "", labs(s->t)/10, labs(s->t)%10);
    puts("");
    if (!(s->fields & CC)) puts("系统未提供剩余电量计数");
    print_session("本段", &m->session);
    print_session("上段", &m->previous);
    printf("开机以来  充 %ld / 放 %ld mAh\n", m->boot_in/1000, m->boot_out/1000);
    if (m->boot_off_ms >= 60000) {
        long sleep_pct = (m->boot_sleep_ms * 100 + m->boot_off_ms / 2) / m->boot_off_ms;
        long idle_ma = (m->boot_off_uah * 3600 + m->boot_off_ms / 2) / m->boot_off_ms;
        long mins = m->boot_off_ms / 60000;
        printf("息屏待机  深睡 %ld%%  均流 %ld mA  (%ldh %02ldm)\n",
               sleep_pct, idle_ma, mins / 60, mins % 60);
    }
    printf("累计  充 %ld / 放 %ld mAh\n", m->total_in/1000, m->total_out/1000);
    if (m->fcc > 0) printf("系统满充容量  %ld mAh\n", m->fcc/1000);
    if (m->design > 0) printf("设计容量  %ld mAh\n", m->design/1000);
    long cap = learned_mah(l);
    if (cap) printf("放电估算容量  约 %ld mAh\n", cap);
    else puts("放电估算容量  等待连续放电跨过 20 个百分点");
    if (l->active) printf("本段学习  %ld%% → %ld%%\n", l->start, l->end);
    if (m->shut_n) {
        stamp(when, m->shut.wall, "%m-%d %H:%M");
        printf("上次低压关机  %ld.%03ld V  %ld%%  %s\n", m->shut.v/1000000,
               m->shut.v/1000%1000, m->shut.cap, when);
    }
    if (!verbose) return;
    printf("\n系统状态 %s  %s %ld%%  剩余 %ld mAh\n", status_name(s->status),
           s->fields & RSOC ? "RSOC" : "SOC", s->rsoc, s->cc/1000);
    if (s->fields & AMP) printf("瞬时电流 %+ld mA（正放负充）\n", s->i/1000);
    if (s->fields & AVG) printf("硬件平均电流 %+ld mA\n", s->avg/1000);
    printf("已结算 %ld 段  上段跨度 %ld 个百分点\n", l->segments, l->last_span);
    printf("开机能量  充 %ld / 放 %ld mWh\n", m->boot_in_uwh/1000, m->boot_out_uwh/1000);
    if (m->boot_off_ms > 0) {
        printf("息屏统计  深睡 %ld min / 息屏 %ld min  消耗 %ld mAh\n",
               m->boot_sleep_ms/60000, m->boot_off_ms/60000, m->boot_off_uah/1000);
    }
    printf("累计能量  充 %ld / 放 %ld mWh\n", m->total_in_uwh/1000, m->total_out_uwh/1000);
    printf("开机采样 %ld 次  CPU %ld ms  低压关机 %ld 次\n", m->samples, m->cpu_ms, m->shut_n);
}
