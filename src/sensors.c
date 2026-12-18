#define _GNU_SOURCE
#include "meter.h"
#include <fcntl.h>
#include <linux/filter.h>
#include <linux/netlink.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

static const char *const names[] = {
    "Unknown", "Charging", "Discharging", "Full", "Not charging"
};

const char *status_name(long status) {
    return status >= UNKNOWN && status <= NOT_CHARGING ? names[status] : names[0];
}

static long status_id(const char *text) {
    for (int j = CHARGING; j <= NOT_CHARGING; j++)
        if (!strncmp(text, names[j], strlen(names[j]))) return j;
    return UNKNOWN;
}

/* Cache descriptors. Reopen on a driver reset. Optional absent nodes stay cold. */
typedef struct { const char *path; int fd; } Node;
#define BAT(key) { BATTERY "/" key, -1 }
static Node counter = BAT("charge_counter"), voltage = BAT("voltage_now");
static Node current = BAT("current_now"), average = BAT("current_avg");
static Node level = BAT("capacity"), temp = BAT("temp"), status = BAT("status");
static Node full = BAT("charge_full"), rated = BAT("charge_full_design");
static Node raw = { QCOM "fg1_rsoc", -1 }, blank = { QCOM "blank_status", -1 };
static Node fg_rm = { QCOM "fg1_rm", -1 };

static bool get(Node *node, long *out, bool optional) {
    if (node->fd == -2) return false;
    if (node->fd < 0) {
        node->fd = open(node->path, O_RDONLY | O_CLOEXEC);
        if (node->fd < 0) {
            if (optional) node->fd = -2;
            return false;
        }
    }
    char b[48];
    ssize_t n = pread(node->fd, b, sizeof(b)-1, 0);
    if (n <= 0) {
        close(node->fd);
        node->fd = -1;
        return false;
    }
    b[n] = 0;
    if (node == &status) {
        *out = status_id(b);
        return true;
    }
    char *end;
    long x = strtol(b, &end, 10);
    if (end == b) return false;
    *out = x;
    return true;
}

void read_ratings(Meter *m) {
    get(&full, &m->fcc, false);
    if (!m->design) get(&rated, &m->design, true);
}

/* charge_counter is mAh on some devices, uAh on others.
 * charge_full and fg1_rm are uAh. Probe once, then scale to uAh. */
static long cc_scale;
static bool cc_scale_set;

static void probe_cc_scale(long raw_cc) {
    long rm;
    if (get(&fg_rm, &rm, true) && rm > 0) {
        cc_scale = raw_cc * 100 < rm ? 1000 : 1;
        cc_scale_set = true;
        return;
    }
    long fcc, pct = 0;
    if (!get(&full, &fcc, false) || fcc <= 0) return;
    if (!get(&raw, &pct, true) || pct <= 0 || pct > 100) {
        if (!get(&level, &pct, false) || pct <= 0 || pct > 100) pct = 0;
    }
    if (pct) {
        long expected = fcc * pct / 100;
        if (expected > 0) {
            cc_scale = raw_cc < expected / 10 ? 1000 : 1;
            cc_scale_set = true;
            return;
        }
    }
    cc_scale = raw_cc * 100 < fcc ? 1000 : 1;
    cc_scale_set = true;
}

static bool counter_value(long *out) {
    long raw_cc;
    if (!get(&counter, &raw_cc, false)) return false;
    if (!cc_scale_set && raw_cc > 0) probe_cc_scale(raw_cc);
    *out = raw_cc * (cc_scale_set ? cc_scale : 1);
    return true;
}

void read_sample(Sample *s, const Sample *previous) {
    s->ms = clock_ms(CLOCK_BOOTTIME);
    s->mono_ms = clock_ms(CLOCK_MONOTONIC);
    s->wall = time(NULL);
#define FILL(bit, node, field, opt) \
    if (!(s->fields & bit) && get(&node, &s->field, opt)) s->fields |= bit
    if (!(s->fields & CC)) {
        long cc;
        if (counter_value(&cc)) { s->cc = cc; s->fields |= CC; }
    }
    FILL(VOLT, voltage, v, false);
    FILL(LEVEL, level, cap, false);
    FILL(STATUS, status, status, false);
    bool detail = !previous || !previous->fields || previous->cap != s->cap ||
                  previous->status != s->status;
    if (detail) { FILL(TEMP, temp, t, false); }
    FILL(RSOC, raw, rsoc, true);
    if (!(s->fields & RSOC)) s->rsoc = s->fields & LEVEL ? s->cap : -1;
    if (s->status != CHARGING && s->status != FULL) {
        FILL(BLANK, blank, blank, true);
    }
    bool falling = previous && (previous->fields & s->fields & CC) && s->cc < previous->cc;
    if (s->rsoc > 0 && s->rsoc <= 90 && s->status != FULL &&
        (s->status != CHARGING || falling)) {
        FILL(AVG, average, avg, true);
    }
    if (detail || low(s) || s->status == CHARGING || !(s->fields & AVG)) {
        FILL(AMP, current, i, false);
    }
#undef FILL
}

int sample_period(const Sample *s) {
    if (low(s)) return 5;
    if (!(s->fields & VOLT) || !(s->fields & CC)) return 30;
    if (s->v < 3200000 || ((s->fields & LEVEL) && s->cap <= 2)) return 15;
    if (s->status == FULL) return 600;
    if (s->status == CHARGING) return s->i < -2000000 ? 30 : 60;
    if (s->blank) return 300;
    return (s->fields & AVG ? s->avg : s->i) > 1500000 ? 60 : 120;
}

/* Filter only this power supply on our own socket, before waking userspace. */
static bool select_battery(int fd) {
    char *path = realpath(BATTERY, NULL);
    if (!path) return false;
    char prefix[512];
    int size = snprintf(prefix, sizeof(prefix), "change@%s", path + 4) + 1;
    free(path);
    if (size <= 1 || size > (int)sizeof(prefix)) return false;
    struct sock_filter code[410];
    int n = 0;
    for (int offset = 0; offset < size;) {
        int bytes = size - offset >= 4 ? 4 : 1;
        uint32_t word = 0;
        for (int j = 0; j < bytes; j++)
            word = (word << 8) | (unsigned char)prefix[offset + j];
        code[n++] = (struct sock_filter)BPF_STMT(BPF_LD | BPF_ABS |
                        (bytes == 4 ? BPF_W : BPF_B), offset);
        code[n++] = (struct sock_filter)BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, word, 1, 0);
        code[n++] = (struct sock_filter)BPF_STMT(BPF_RET | BPF_K, 0);
        offset += bytes;
    }
    code[n++] = (struct sock_filter)BPF_STMT(BPF_RET | BPF_K, 8192);
    struct sock_fprog p = { .len = n, .filter = code };
    return setsockopt(fd, SOL_SOCKET, SO_ATTACH_FILTER, &p, sizeof(p)) == 0;
}

int battery_events(void) {
    int fd = socket(AF_NETLINK, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC,
                    NETLINK_KOBJECT_UEVENT);
    if (fd < 0) return -1;
    struct sockaddr_nl addr = { .nl_family = AF_NETLINK, .nl_groups = 1 };
    if (select_battery(fd) && bind(fd, (struct sockaddr *)&addr, sizeof(addr)) == 0)
        return fd;
    close(fd);
    return -1;
}

static Sample unpack(char *msg) {
    Sample s = {0};
    for (char *p = msg; *p; p += strlen(p) + 1) {
        if (strncmp(p, "POWER_SUPPLY_", 13)) continue;
        const char *v = p + 13;
#define FIELD(key, bit, member) \
        if (!strncmp(v, key "=", sizeof(key))) { \
            s.member = strtol(v + sizeof(key), NULL, 10); \
            s.fields |= bit; \
            continue; \
        }
        FIELD("VOLTAGE_NOW", VOLT, v)
        FIELD("CURRENT_NOW", AMP, i)
        FIELD("CURRENT_AVG", AVG, avg)
        FIELD("TEMP", TEMP, t)
        FIELD("CAPACITY", LEVEL, cap)
#undef FIELD
        if (!strncmp(v, "STATUS=", 7)) {
            s.status = status_id(v + 7);
            s.fields |= STATUS;
        }
    }
    return s;
}

bool next_event(int fd, const Sample *last, Sample *s) {
    /* Drain bursts, use the latest report. Ignore unrelated numerical jitter. */
    char msg[8194];
    for (int j = 0; j < 64; j++) {
        struct sockaddr_nl src = {0};
        socklen_t len = sizeof(src);
        ssize_t n = recvfrom(fd, msg, sizeof(msg)-2, 0, (struct sockaddr *)&src, &len);
        if (n <= 0) break;
        if (src.nl_pid) continue;
        msg[n] = msg[n+1] = 0;
        *s = unpack(msg);
    }
    if ((s->fields & VOLT) && low(last) != low(s)) return true;
    if ((s->fields & STATUS) && last->status != s->status) return true;
    if (low(last)) return false;
    return (s->fields & LEVEL) && s->cap != last->cap &&
           clock_ms(CLOCK_BOOTTIME) - last->ms >= 30000;
}
