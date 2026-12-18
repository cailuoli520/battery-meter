#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <time.h>

#define CRITICAL_UV 3000000L
#define MIN_SPAN 20L
#define SAVE_MS (15L * 60 * 1000)
#define PACKET_PATH ".meter.sock"
#ifndef BATTERY
#define BATTERY "/sys/class/power_supply/battery"
#endif
#ifndef QCOM
#define QCOM "/sys/class/qcom-battery/"
#endif

enum Power { UNKNOWN, CHARGING, DISCHARGING, FULL, NOT_CHARGING };
enum { CC = 1, VOLT = 2, AMP = 4, TEMP = 8, LEVEL = 16, STATUS = 32,
       AVG = 64, RSOC = 128, BLANK = 256 };

/* uAh, uV, uA, 0.1 C, milliseconds on CLOCK_BOOTTIME, wall seconds. */
typedef struct {
    long fields, cc, v, i, avg, t, cap, rsoc, status, blank, ms, mono_ms, wall;
} Sample;

typedef struct {
    long dir, start_cap, end_cap, uah, uwh;
} Session;

typedef struct {
    long num, den, segments, last_span;     /* decayed sum(100*d*q), sum(d*d) */
    long active, start, end, twice_uams, at_edge;
} Learning;

typedef struct {
    char boot_id[48];
    Sample last, shut;
    Session session, previous;
    Learning learn;
    long boot_in, boot_out, total_in, total_out;
    long boot_in_uwh, boot_out_uwh, total_in_uwh, total_out_uwh;
    long boot_off_ms, boot_sleep_ms, boot_off_uah;
    long fcc, design, shut_n, net, samples, cpu_ms;
} Meter;

static inline bool low(const Sample *s) {
    return (s->fields & VOLT) && s->v > 0 && s->v < CRITICAL_UV;
}

static inline long clock_ms(clockid_t id) {
    struct timespec t;
    clock_gettime(id, &t);
    return t.tv_sec * 1000L + t.tv_nsec / 1000000;
}

const char *status_name(long status);
void read_sample(Sample *s, const Sample *previous);
void read_ratings(Meter *m);
int battery_events(void);
bool next_event(int fd, const Sample *last, Sample *s);
int sample_period(const Sample *s);
void account(Meter *m, const Sample *s);
long learned_mah(const Learning *l);
void finish_learning(Learning *l);
void load_meter(Meter *m, bool writer);
void save_meter(const Meter *m);
void log_change(const Meter *m);
void low_snapshot(const Meter *m, bool was_low);
void report(const Meter *m, bool verbose);
