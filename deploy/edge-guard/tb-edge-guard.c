/*
 * TB710FU Edge Mistouch Rejection Daemon (tb-edge-guard)
 *
 * Grabs the physical NVTCapacitiveTouchScreen evdev device (EVIOCGRAB) and
 * exposes a filtered virtual touchscreen ("TB710FU TouchScreen") via /dev/uinput.
 *
 * Features:
 *   - Sub-millisecond C event loop (zero CPU when idle via poll()).
 *   - Fail-safe: on exit/crash, kernel releases EVIOCGRAB and raw touch works.
 *   - Does not touch NVTCapacitivePen (stylus near edges stays unaffected).
 *   - Screen-orientation aware (transform 0..3 pushed by tb-edge-orient).
 *   - Three user-selectable modes:
 *       * block_tap (default): suppress taps & resting holds in edge zone,
 *         allow deliberate inward swipes past edge boundary.
 *       * strict: suppress all touches starting in edge zone.
 *       * smart: suppress holds (>smart_tap_ms), large palm contacts, and
 *         edge touches while another finger is active; allow single quick
 *         fingertip taps (replayed cleanly on lift) and inward swipes.
 *   - Unix domain socket IPC (/run/tb-edge-guard/control.sock) for instant
 *     config updates from GNOME Settings and live touch visualization during
 *     fullscreen edge calibration.
 */

#define _GNU_SOURCE
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <linux/uinput.h>
#include <math.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#define RAW_TOUCH_NAME "NVTCapacitiveTouchScreen"
#define VIRT_TOUCH_NAME "TB710FU TouchScreen"
#define CONFIG_DIR "/etc/tb-edge-guard"
#define CONFIG_PATH "/etc/tb-edge-guard/config.json"
#define RUN_DIR "/run/tb-edge-guard"
#define SOCK_PATH "/run/tb-edge-guard/control.sock"

/* Lenovo Legion Pad Pro GT (TB710FU): 11.1" 16:10 (3200x2000) */
#define PHYS_W_MM 239.0
#define PHYS_H_MM 149.4

#define MAX_SLOTS 16
#define MAX_CLIENTS 8
#define MAX_MONITORS 4
#define SWIPE_OUT_MARGIN_MM 2.0
#define SMART_TAP_MAX_MOVE_MM 3.5
#define PENDING_SWIPE_TIMEOUT_MS 450
#define TAP_REPLAY_HOLD_MS 16

typedef enum {
    MODE_BLOCK_TAP = 0,
    MODE_STRICT = 1,
    MODE_SMART = 2,
} EdgeMode;

typedef enum {
    SLOT_IDLE = 0,
    SLOT_ACCEPTED = 1,
    SLOT_PENDING = 2,
    SLOT_REJECTED = 3,
} SlotState;

typedef struct {
    bool enabled;
    EdgeMode mode;
    bool follow_rotation;
    bool independent_edges;
    double left_mm;
    double right_mm;
    double top_mm;
    double bottom_mm;
    int palm_major;
    int smart_tap_ms;
} Config;

typedef struct {
    /* Raw input tracking */
    bool raw_active;
    bool prev_raw_active;
    int32_t raw_tid;
    int32_t x;
    int32_t y;
    int32_t major;
    int32_t pressure;

    /* Filtering state */
    SlotState state;
    int64_t down_ms;
    int32_t down_x;
    int32_t down_y;
    int32_t max_major;
    bool tap_disqualified; /* moved too far, held too long, or multi-finger active */

    /* Output shadow state (exact state currently emitted to uinput) */
    bool out_active;
    int32_t out_tid;
    int64_t replay_up_due_ms; /* >0 if a synthetic quick-tap UP is pending */
} Slot;

typedef struct {
    int fd;
    bool monitor;
    char rbuf[2048];
    size_t rlen;
} Client;

static volatile sig_atomic_t g_stop = 0;

static Config g_cfg = {
    .enabled = true,
    .mode = MODE_BLOCK_TAP,
    .follow_rotation = true,
    .independent_edges = false,
    .left_mm = 5.0,
    .right_mm = 5.0,
    .top_mm = 0.0,
    .bottom_mm = 0.0,
    .palm_major = 55,
    .smart_tap_ms = 220,
};

static const char *g_opt_raw_name = RAW_TOUCH_NAME;
static const char *g_opt_virt_name = VIRT_TOUCH_NAME;
static const char *g_opt_config_path = CONFIG_PATH;
static const char *g_opt_sock_path = SOCK_PATH;

static int g_transform = 0; /* Mutter DisplayConfig transform: 0..3 */
static int g_raw_fd = -1;
static char g_raw_path[300] = "";
static int g_uinput_fd = -1;
static int g_sock_fd = -1;
static bool g_grabbed = false;

static int32_t g_max_x = 32000;
static int32_t g_max_y = 20000;
static int32_t g_max_major = 255;
static int32_t g_max_pressure = 1000;
static int32_t g_max_slot = 9;

static double g_units_per_mm_x = 32000.0 / PHYS_W_MM;
static double g_units_per_mm_y = 20000.0 / PHYS_H_MM;

static Slot g_slots[MAX_SLOTS];
static int g_raw_cur_slot = 0;
static int g_out_cur_slot = -1;
static bool g_out_btn_touch = false;
static int32_t g_next_tid = 1;

static uint64_t g_blocked_count = 0;
static uint64_t g_accepted_count = 0;

static Client g_clients[MAX_CLIENTS];

static void on_signal(int sig) {
    (void)sig;
    g_stop = 1;
}

static int64_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static const char *mode_to_str(EdgeMode m) {
    switch (m) {
        case MODE_STRICT:
            return "strict";
        case MODE_SMART:
            return "smart";
        case MODE_BLOCK_TAP:
        default:
            return "block_tap";
    }
}

static EdgeMode str_to_mode(const char *s) {
    if (!s)
        return MODE_BLOCK_TAP;
    if (strcmp(s, "strict") == 0)
        return MODE_STRICT;
    if (strcmp(s, "smart") == 0)
        return MODE_SMART;
    return MODE_BLOCK_TAP;
}

static double clamp_d(double v, double lo, double hi) {
    if (v < lo)
        return lo;
    if (v > hi)
        return hi;
    return v;
}

static int clamp_i(int v, int lo, int hi) {
    if (v < lo)
        return lo;
    if (v > hi)
        return hi;
    return v;
}

/* ---------- Screen coordinate transform ---------- */

static void hw_to_screen_with_transform(int32_t hx, int32_t hy, int t, int32_t *sx, int32_t *sy,
                                        int32_t *sw, int32_t *sh) {
    switch (t & 3) {
        case 1: /* left-up: panel rotated 90 deg CW -> native left is screen top */
            *sx = g_max_y - hy;
            *sy = hx;
            *sw = g_max_y;
            *sh = g_max_x;
            break;
        case 2: /* bottom-up: 180 deg */
            *sx = g_max_x - hx;
            *sy = g_max_y - hy;
            *sw = g_max_x;
            *sh = g_max_y;
            break;
        case 3: /* right-up: panel rotated 90 deg CCW -> native right is screen top */
            *sx = hy;
            *sy = g_max_x - hx;
            *sw = g_max_y;
            *sh = g_max_x;
            break;
        case 0:
        default:
            *sx = hx;
            *sy = hy;
            *sw = g_max_x;
            *sh = g_max_y;
            break;
    }
}

static void hw_to_screen(int32_t hx, int32_t hy, int32_t *sx, int32_t *sy,
                         int32_t *sw, int32_t *sh) {
    int t = g_cfg.follow_rotation ? (g_transform & 3) : 0;
    hw_to_screen_with_transform(hx, hy, t, sx, sy, sw, sh);
}

static void screen_edge_thresholds(double extra_mm, double *left_u, double *right_u,
                                   double *top_u, double *bottom_u) {
    int t = g_cfg.follow_rotation ? (g_transform & 3) : 0;
    double upm_x = (t == 1 || t == 3) ? g_units_per_mm_y : g_units_per_mm_x;
    double upm_y = (t == 1 || t == 3) ? g_units_per_mm_x : g_units_per_mm_y;

    double l_mm = g_cfg.left_mm;
    double r_mm = g_cfg.independent_edges ? g_cfg.right_mm : g_cfg.left_mm;
    double t_mm = g_cfg.top_mm;
    double b_mm = g_cfg.independent_edges ? g_cfg.bottom_mm : g_cfg.top_mm;

    *left_u = (l_mm > 0.0) ? (l_mm + extra_mm) * upm_x : 0.0;
    *right_u = (r_mm > 0.0) ? (r_mm + extra_mm) * upm_x : 0.0;
    *top_u = (t_mm > 0.0) ? (t_mm + extra_mm) * upm_y : 0.0;
    *bottom_u = (b_mm > 0.0) ? (b_mm + extra_mm) * upm_y : 0.0;
}

static bool point_in_edge_zone(int32_t hx, int32_t hy, double extra_mm) {
    int32_t sx, sy, sw, sh;
    hw_to_screen(hx, hy, &sx, &sy, &sw, &sh);

    double lu, ru, tu, bu;
    screen_edge_thresholds(extra_mm, &lu, &ru, &tu, &bu);

    if (lu > 0.0 && sx < lu)
        return true;
    if (ru > 0.0 && (sw - sx) < ru)
        return true;
    if (tu > 0.0 && sy < tu)
        return true;
    if (bu > 0.0 && (sh - sy) < bu)
        return true;
    return false;
}

static double dist_mm(int32_t x1, int32_t y1, int32_t x2, int32_t y2) {
    double dx = (double)(x2 - x1) / g_units_per_mm_x;
    double dy = (double)(y2 - y1) / g_units_per_mm_y;
    return sqrt(dx * dx + dy * dy);
}

/* ---------- Config persistence (minimal safe JSON parser/writer) ---------- */

static bool json_get_bool(const char *js, const char *key, bool *out) {
    char pat[64];
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    const char *p = strstr(js, pat);
    if (!p)
        return false;
    p = strchr(p + strlen(pat), ':');
    if (!p)
        return false;
    p++;
    while (*p && isspace((unsigned char)*p))
        p++;
    if (strncmp(p, "true", 4) == 0) {
        *out = true;
        return true;
    }
    if (strncmp(p, "false", 5) == 0) {
        *out = false;
        return true;
    }
    return false;
}

static bool json_get_double(const char *js, const char *key, double *out) {
    char pat[64];
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    const char *p = strstr(js, pat);
    if (!p)
        return false;
    p = strchr(p + strlen(pat), ':');
    if (!p)
        return false;
    p++;
    while (*p && isspace((unsigned char)*p))
        p++;
    char *end = NULL;
    double v = strtod(p, &end);
    if (end == p)
        return false;
    *out = v;
    return true;
}

static bool json_get_string(const char *js, const char *key, char *out, size_t cap) {
    char pat[64];
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    const char *p = strstr(js, pat);
    if (!p)
        return false;
    p = strchr(p + strlen(pat), ':');
    if (!p)
        return false;
    p++;
    while (*p && isspace((unsigned char)*p))
        p++;
    if (*p != '"')
        return false;
    p++;
    size_t i = 0;
    while (*p && *p != '"' && i + 1 < cap) {
        if (*p == '\\' && p[1])
            p++;
        out[i++] = *p++;
    }
    out[i] = '\0';
    return true;
}

static void apply_config_json(const char *js) {
    bool b;
    double d;
    char s[64];

    if (json_get_bool(js, "enabled", &b))
        g_cfg.enabled = b;
    if (json_get_string(js, "mode", s, sizeof(s)))
        g_cfg.mode = str_to_mode(s);
    if (json_get_bool(js, "follow_rotation", &b))
        g_cfg.follow_rotation = b;
    if (json_get_bool(js, "independent_edges", &b))
        g_cfg.independent_edges = b;
    if (json_get_double(js, "left_mm", &d))
        g_cfg.left_mm = clamp_d(d, 0.0, 30.0);
    if (json_get_double(js, "right_mm", &d))
        g_cfg.right_mm = clamp_d(d, 0.0, 30.0);
    if (json_get_double(js, "top_mm", &d))
        g_cfg.top_mm = clamp_d(d, 0.0, 25.0);
    if (json_get_double(js, "bottom_mm", &d))
        g_cfg.bottom_mm = clamp_d(d, 0.0, 25.0);
    if (json_get_double(js, "palm_major", &d))
        g_cfg.palm_major = clamp_i((int)llround(d), 0, 255);
    if (json_get_double(js, "smart_tap_ms", &d))
        g_cfg.smart_tap_ms = clamp_i((int)llround(d), 80, 500);

    if (!g_cfg.independent_edges) {
        g_cfg.right_mm = g_cfg.left_mm;
        g_cfg.bottom_mm = g_cfg.top_mm;
    }
}

static void load_config(void) {
    FILE *f = fopen(g_opt_config_path, "r");
    if (!f)
        return;
    char buf[4096];
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    buf[n] = '\0';
    apply_config_json(buf);
}

static void save_config(void) {
    if (strcmp(g_opt_config_path, CONFIG_PATH) == 0)
        mkdir(CONFIG_DIR, 0755);
    char tmp[256];
    snprintf(tmp, sizeof(tmp), "%s.tmp.%d", g_opt_config_path, (int)getpid());
    FILE *f = fopen(tmp, "w");
    if (!f)
        return;
    fprintf(f,
            "{\n"
            "  \"enabled\": %s,\n"
            "  \"mode\": \"%s\",\n"
            "  \"follow_rotation\": %s,\n"
            "  \"independent_edges\": %s,\n"
            "  \"left_mm\": %.1f,\n"
            "  \"right_mm\": %.1f,\n"
            "  \"top_mm\": %.1f,\n"
            "  \"bottom_mm\": %.1f,\n"
            "  \"palm_major\": %d,\n"
            "  \"smart_tap_ms\": %d\n"
            "}\n",
            g_cfg.enabled ? "true" : "false",
            mode_to_str(g_cfg.mode),
            g_cfg.follow_rotation ? "true" : "false",
            g_cfg.independent_edges ? "true" : "false",
            g_cfg.left_mm, g_cfg.right_mm, g_cfg.top_mm, g_cfg.bottom_mm,
            g_cfg.palm_major, g_cfg.smart_tap_ms);
    fflush(f);
    fsync(fileno(f));
    fclose(f);
    chmod(tmp, 0644);
    rename(tmp, g_opt_config_path);
}

/* ---------- Live monitor broadcast ---------- */

static void notify_monitors(int slot, const char *state_str, int32_t hx, int32_t hy, int32_t major) {
    bool any = false;
    for (int i = 0; i < MAX_CLIENTS; i++) {
        if (g_clients[i].fd >= 0 && g_clients[i].monitor) {
            any = true;
            break;
        }
    }
    if (!any)
        return;

    int32_t sx, sy, sw, sh;
    hw_to_screen_with_transform(hx, hy, g_transform, &sx, &sy, &sw, &sh);

    char msg[256];
    int len = snprintf(msg, sizeof(msg),
                       "{\"ev\":\"touch\",\"slot\":%d,\"state\":\"%s\","
                       "\"hx\":%d,\"hy\":%d,\"sx\":%d,\"sy\":%d,"
                       "\"sw\":%d,\"sh\":%d,\"major\":%d,"
                       "\"blocked\":%llu,\"accepted\":%llu}\n",
                       slot, state_str, hx, hy, sx, sy, sw, sh, major,
                       (unsigned long long)g_blocked_count,
                       (unsigned long long)g_accepted_count);
    if (len <= 0)
        return;

    for (int i = 0; i < MAX_CLIENTS; i++) {
        if (g_clients[i].fd >= 0 && g_clients[i].monitor) {
            ssize_t w = send(g_clients[i].fd, msg, (size_t)len, MSG_DONTWAIT | MSG_NOSIGNAL);
            if (w < 0 && errno != EAGAIN && errno != EWOULDBLOCK) {
                close(g_clients[i].fd);
                g_clients[i].fd = -1;
                g_clients[i].monitor = false;
            }
        }
    }
}

/* ---------- uinput virtual touchscreen ---------- */

static void uinput_emit(uint16_t type, uint16_t code, int32_t val) {
    if (g_uinput_fd < 0)
        return;
    struct input_event ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = type;
    ev.code = code;
    ev.value = val;
    ssize_t r = write(g_uinput_fd, &ev, sizeof(ev));
    (void)r;
}

static void uinput_select_slot(int slot) {
    if (g_out_cur_slot != slot) {
        uinput_emit(EV_ABS, ABS_MT_SLOT, slot);
        g_out_cur_slot = slot;
    }
}

static void uinput_sync_btn_touch(void) {
    bool any = false;
    for (int i = 0; i < MAX_SLOTS; i++) {
        if (g_slots[i].out_active) {
            any = true;
            break;
        }
    }
    if (any != g_out_btn_touch) {
        uinput_emit(EV_KEY, BTN_TOUCH, any ? 1 : 0);
        g_out_btn_touch = any;
    }
}

static void uinput_syn_report(void) {
    uinput_sync_btn_touch();
    uinput_emit(EV_SYN, SYN_REPORT, 0);
}

static int32_t alloc_tid(void) {
    int32_t tid = g_next_tid++;
    if (g_next_tid > 60000)
        g_next_tid = 1;
    return tid;
}

static void uinput_slot_down(int slot, int32_t x, int32_t y, int32_t major, int32_t pressure) {
    Slot *s = &g_slots[slot];
    if (s->out_active)
        return;
    s->out_active = true;
    s->out_tid = alloc_tid();
    s->replay_up_due_ms = 0;

    uinput_select_slot(slot);
    uinput_emit(EV_ABS, ABS_MT_TRACKING_ID, s->out_tid);
    uinput_emit(EV_ABS, ABS_MT_POSITION_X, x);
    uinput_emit(EV_ABS, ABS_MT_POSITION_Y, y);
    uinput_emit(EV_ABS, ABS_MT_TOUCH_MAJOR, major > 0 ? major : 10);
    uinput_emit(EV_ABS, ABS_MT_PRESSURE, pressure > 0 ? pressure : g_max_pressure);
}

static void uinput_slot_move(int slot, int32_t x, int32_t y, int32_t major, int32_t pressure) {
    Slot *s = &g_slots[slot];
    if (!s->out_active)
        return;
    uinput_select_slot(slot);
    uinput_emit(EV_ABS, ABS_MT_POSITION_X, x);
    uinput_emit(EV_ABS, ABS_MT_POSITION_Y, y);
    uinput_emit(EV_ABS, ABS_MT_TOUCH_MAJOR, major > 0 ? major : 10);
    uinput_emit(EV_ABS, ABS_MT_PRESSURE, pressure > 0 ? pressure : g_max_pressure);
}

static void uinput_slot_up(int slot) {
    Slot *s = &g_slots[slot];
    if (!s->out_active)
        return;
    s->out_active = false;
    s->out_tid = -1;
    s->replay_up_due_ms = 0;

    uinput_select_slot(slot);
    uinput_emit(EV_ABS, ABS_MT_TOUCH_MAJOR, 0);
    uinput_emit(EV_ABS, ABS_MT_PRESSURE, 0);
    uinput_emit(EV_ABS, ABS_MT_TRACKING_ID, -1);
}

static void uinput_release_all(void) {
    bool changed = false;
    for (int i = 0; i < MAX_SLOTS; i++) {
        if (g_slots[i].out_active) {
            uinput_slot_up(i);
            changed = true;
        }
        g_slots[i].state = SLOT_IDLE;
        g_slots[i].raw_active = false;
        g_slots[i].prev_raw_active = false;
        g_slots[i].replay_up_due_ms = 0;
    }
    if (changed || g_out_btn_touch)
        uinput_syn_report();
}

static void setup_abs(int fd, uint16_t code, int32_t minv, int32_t maxv, int32_t res) {
    struct uinput_abs_setup abs;
    memset(&abs, 0, sizeof(abs));
    abs.code = code;
    abs.absinfo.minimum = minv;
    abs.absinfo.maximum = maxv;
    abs.absinfo.resolution = res;
    ioctl(fd, UI_ABS_SETUP, &abs);
}

static int create_uinput_device(void) {
    int fd = open("/dev/uinput", O_WRONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) {
        fprintf(stderr, "[tb-edge-guard] open /dev/uinput failed: %s\n", strerror(errno));
        return -1;
    }

    ioctl(fd, UI_SET_EVBIT, EV_SYN);
    ioctl(fd, UI_SET_EVBIT, EV_KEY);
    ioctl(fd, UI_SET_EVBIT, EV_ABS);

    ioctl(fd, UI_SET_KEYBIT, BTN_TOUCH);
    ioctl(fd, UI_SET_KEYBIT, KEY_POWER);
    ioctl(fd, UI_SET_KEYBIT, KEY_WAKEUP);

    ioctl(fd, UI_SET_PROPBIT, INPUT_PROP_DIRECT);

    ioctl(fd, UI_SET_ABSBIT, ABS_MT_SLOT);
    ioctl(fd, UI_SET_ABSBIT, ABS_MT_TRACKING_ID);
    ioctl(fd, UI_SET_ABSBIT, ABS_MT_POSITION_X);
    ioctl(fd, UI_SET_ABSBIT, ABS_MT_POSITION_Y);
    ioctl(fd, UI_SET_ABSBIT, ABS_MT_TOUCH_MAJOR);
    ioctl(fd, UI_SET_ABSBIT, ABS_MT_PRESSURE);

    int32_t res_x = (int32_t)llround(g_units_per_mm_x);
    int32_t res_y = (int32_t)llround(g_units_per_mm_y);

    setup_abs(fd, ABS_MT_SLOT, 0, g_max_slot, 0);
    setup_abs(fd, ABS_MT_TRACKING_ID, 0, 65535, 0);
    setup_abs(fd, ABS_MT_POSITION_X, 0, g_max_x, res_x);
    setup_abs(fd, ABS_MT_POSITION_Y, 0, g_max_y, res_y);
    setup_abs(fd, ABS_MT_TOUCH_MAJOR, 0, g_max_major, 0);
    setup_abs(fd, ABS_MT_PRESSURE, 0, g_max_pressure, 0);

    ioctl(fd, UI_SET_PHYS, "tb-edge-guard/ts");

    struct uinput_setup usetup;
    memset(&usetup, 0, sizeof(usetup));
    usetup.id.bustype = BUS_VIRTUAL;
    usetup.id.vendor = 0x7b71;
    usetup.id.product = 0x0001;
    usetup.id.version = 1;
    snprintf(usetup.name, sizeof(usetup.name), "%s", g_opt_virt_name);

    if (ioctl(fd, UI_DEV_SETUP, &usetup) < 0) {
        fprintf(stderr, "[tb-edge-guard] UI_DEV_SETUP failed: %s\n", strerror(errno));
        close(fd);
        return -1;
    }
    if (ioctl(fd, UI_DEV_CREATE) < 0) {
        fprintf(stderr, "[tb-edge-guard] UI_DEV_CREATE failed: %s\n", strerror(errno));
        close(fd);
        return -1;
    }
    return fd;
}

/* ---------- Find & grab physical touchscreen ---------- */

static int find_and_open_raw_touch(void) {
    DIR *dir = opendir("/dev/input");
    if (!dir)
        return -1;
    struct dirent *de;
    int found_fd = -1;
    while ((de = readdir(dir)) != NULL) {
        if (strncmp(de->d_name, "event", 5) != 0)
            continue;
        char path[300];
        snprintf(path, sizeof(path), "/dev/input/%s", de->d_name);
        int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0)
            continue;
        char name[128] = {0};
        if (ioctl(fd, EVIOCGNAME(sizeof(name)), name) >= 0 &&
            strcmp(name, g_opt_raw_name) == 0) {
            /* Query actual ABS ranges */
            struct input_absinfo ai;
            if (ioctl(fd, EVIOCGABS(ABS_MT_POSITION_X), &ai) == 0 && ai.maximum > 0)
                g_max_x = ai.maximum;
            if (ioctl(fd, EVIOCGABS(ABS_MT_POSITION_Y), &ai) == 0 && ai.maximum > 0)
                g_max_y = ai.maximum;
            if (ioctl(fd, EVIOCGABS(ABS_MT_TOUCH_MAJOR), &ai) == 0 && ai.maximum > 0)
                g_max_major = ai.maximum;
            if (ioctl(fd, EVIOCGABS(ABS_MT_PRESSURE), &ai) == 0 && ai.maximum > 0)
                g_max_pressure = ai.maximum;
            if (ioctl(fd, EVIOCGABS(ABS_MT_SLOT), &ai) == 0 && ai.maximum > 0) {
                g_max_slot = ai.maximum < (MAX_SLOTS - 1) ? ai.maximum : (MAX_SLOTS - 1);
                g_raw_cur_slot = clamp_i(ai.value, 0, g_max_slot);
            }
            g_units_per_mm_x = (double)g_max_x / PHYS_W_MM;
            g_units_per_mm_y = (double)g_max_y / PHYS_H_MM;

            snprintf(g_raw_path, sizeof(g_raw_path), "%s", path);
            found_fd = fd;
            break;
        }
        close(fd);
    }
    closedir(dir);

    if (found_fd >= 0) {
        if (ioctl(found_fd, EVIOCGRAB, 1) == 0) {
            g_grabbed = true;
            fprintf(stderr, "[tb-edge-guard] grabbed %s (%s, %dx%d, slots 0..%d)\n",
                    g_raw_path, g_opt_raw_name, g_max_x, g_max_y, g_max_slot);
        } else {
            fprintf(stderr, "[tb-edge-guard] EVIOCGRAB on %s failed: %s\n",
                    g_raw_path, strerror(errno));
            close(found_fd);
            return -1;
        }
    }
    return found_fd;
}

/* ---------- Filtering state machine ---------- */

static bool any_accepted_slot_other_than(int skip_slot) {
    for (int i = 0; i <= g_max_slot; i++) {
        if (i != skip_slot && g_slots[i].state == SLOT_ACCEPTED)
            return true;
    }
    return false;
}

static void reject_pending_slots_other_than(int skip_slot) {
    for (int i = 0; i <= g_max_slot; i++) {
        if (i != skip_slot && g_slots[i].state == SLOT_PENDING) {
            g_slots[i].state = SLOT_REJECTED;
            g_slots[i].tap_disqualified = true;
            g_blocked_count++;
            notify_monitors(i, "rejected", g_slots[i].x, g_slots[i].y, g_slots[i].major);
        }
    }
}

static void process_syn_frame(void) {
    int64_t now = now_ms();
    bool need_sync = false;

    /* Pass 1: handle newly pressed normal (non-edge) touches first so they can
     * immediately disqualify any pending resting edge touches. */
    for (int i = 0; i <= g_max_slot; i++) {
        Slot *s = &g_slots[i];
        if (s->raw_active && !s->prev_raw_active) {
            /* If a previous quick-tap replay UP was still pending on this slot,
             * flush it immediately before starting a new touch on the same slot. */
            if (s->out_active && s->replay_up_due_ms > 0) {
                uinput_slot_up(i);
                uinput_syn_report();
            }

            s->down_ms = now;
            s->down_x = s->x;
            s->down_y = s->y;
            s->max_major = s->major;
            s->tap_disqualified = false;

            bool in_edge = g_cfg.enabled && point_in_edge_zone(s->x, s->y, 0.0);
            if (!in_edge) {
                s->state = SLOT_ACCEPTED;
                g_accepted_count++;
                reject_pending_slots_other_than(i);
                uinput_slot_down(i, s->x, s->y, s->major, s->pressure);
                need_sync = true;
                notify_monitors(i, "accepted", s->x, s->y, s->major);
            } else {
                if (g_cfg.mode == MODE_STRICT) {
                    s->state = SLOT_REJECTED;
                    g_blocked_count++;
                    notify_monitors(i, "rejected", s->x, s->y, s->major);
                } else if (g_cfg.mode == MODE_BLOCK_TAP) {
                    if (any_accepted_slot_other_than(i)) {
                        s->state = SLOT_REJECTED;
                        g_blocked_count++;
                        notify_monitors(i, "rejected", s->x, s->y, s->major);
                    } else {
                        s->state = SLOT_PENDING;
                        s->tap_disqualified = true; /* never replay taps in block_tap mode */
                        notify_monitors(i, "pending", s->x, s->y, s->major);
                    }
                } else { /* MODE_SMART */
                    bool is_palm = (g_cfg.palm_major > 0 && s->major >= g_cfg.palm_major);
                    if (is_palm || any_accepted_slot_other_than(i)) {
                        s->state = SLOT_REJECTED;
                        s->tap_disqualified = true;
                        g_blocked_count++;
                        notify_monitors(i, "rejected", s->x, s->y, s->major);
                    } else {
                        s->state = SLOT_PENDING;
                        notify_monitors(i, "pending", s->x, s->y, s->major);
                    }
                }
            }
        }
    }

    /* Pass 2: handle ongoing moves and lifts */
    for (int i = 0; i <= g_max_slot; i++) {
        Slot *s = &g_slots[i];

        if (s->raw_active && s->prev_raw_active) {
            if (s->major > s->max_major)
                s->max_major = s->major;

            if (s->state == SLOT_ACCEPTED) {
                uinput_slot_move(i, s->x, s->y, s->major, s->pressure);
                need_sync = true;
                notify_monitors(i, "accepted", s->x, s->y, s->major);
            } else if (s->state == SLOT_PENDING) {
                int64_t age = now - s->down_ms;
                if (g_cfg.mode == MODE_SMART && g_cfg.palm_major > 0 &&
                    s->max_major >= g_cfg.palm_major) {
                    s->state = SLOT_REJECTED;
                    s->tap_disqualified = true;
                    g_blocked_count++;
                    notify_monitors(i, "rejected", s->x, s->y, s->major);
                } else if (!point_in_edge_zone(s->x, s->y, SWIPE_OUT_MARGIN_MM) &&
                           age <= PENDING_SWIPE_TIMEOUT_MS) {
                    /* Deliberate inward swipe out of edge zone -> promote! */
                    s->state = SLOT_ACCEPTED;
                    g_accepted_count++;
                    uinput_slot_down(i, s->down_x, s->down_y, s->major, s->pressure);
                    uinput_syn_report();
                    uinput_slot_move(i, s->x, s->y, s->major, s->pressure);
                    need_sync = true;
                    notify_monitors(i, "accepted", s->x, s->y, s->major);
                } else if (age > PENDING_SWIPE_TIMEOUT_MS) {
                    s->state = SLOT_REJECTED;
                    s->tap_disqualified = true;
                    g_blocked_count++;
                    notify_monitors(i, "rejected", s->x, s->y, s->major);
                } else {
                    if (age > g_cfg.smart_tap_ms ||
                        dist_mm(s->down_x, s->down_y, s->x, s->y) > SMART_TAP_MAX_MOVE_MM) {
                        s->tap_disqualified = true;
                    }
                    notify_monitors(i, "pending", s->x, s->y, s->major);
                }
            } else if (s->state == SLOT_REJECTED) {
                notify_monitors(i, "rejected", s->x, s->y, s->major);
            }
        } else if (!s->raw_active && s->prev_raw_active) {
            /* Finger lifted */
            if (s->state == SLOT_ACCEPTED) {
                uinput_slot_up(i);
                need_sync = true;
            } else if (s->state == SLOT_PENDING) {
                int64_t age = now - s->down_ms;
                bool allow_tap = (g_cfg.mode == MODE_SMART) &&
                                 !s->tap_disqualified &&
                                 age <= g_cfg.smart_tap_ms &&
                                 dist_mm(s->down_x, s->down_y, s->x, s->y) <= SMART_TAP_MAX_MOVE_MM &&
                                 !(g_cfg.palm_major > 0 && s->max_major >= g_cfg.palm_major) &&
                                 !any_accepted_slot_other_than(i);
                if (allow_tap) {
                    g_accepted_count++;
                    uinput_slot_down(i, s->down_x, s->down_y, s->major, s->pressure);
                    s->replay_up_due_ms = now + TAP_REPLAY_HOLD_MS;
                    need_sync = true;
                    notify_monitors(i, "accepted", s->down_x, s->down_y, s->major);
                } else {
                    g_blocked_count++;
                    notify_monitors(i, "rejected", s->x, s->y, s->major);
                }
            }
            s->state = SLOT_IDLE;
            notify_monitors(i, "up", s->x, s->y, 0);
        }

        s->prev_raw_active = s->raw_active;
    }

    if (need_sync)
        uinput_syn_report();
}

static void check_timers(void) {
    int64_t now = now_ms();
    bool need_sync = false;

    for (int i = 0; i <= g_max_slot; i++) {
        Slot *s = &g_slots[i];
        if (s->out_active && s->replay_up_due_ms > 0 && now >= s->replay_up_due_ms) {
            uinput_slot_up(i);
            need_sync = true;
        }
        if (s->state == SLOT_PENDING && s->raw_active) {
            int64_t age = now - s->down_ms;
            if (age > PENDING_SWIPE_TIMEOUT_MS) {
                s->state = SLOT_REJECTED;
                s->tap_disqualified = true;
                g_blocked_count++;
                notify_monitors(i, "rejected", s->x, s->y, s->major);
            }
        }
    }

    if (need_sync)
        uinput_syn_report();
}

static int compute_poll_timeout_ms(void) {
    int64_t now = now_ms();
    int best = -1;

    for (int i = 0; i <= g_max_slot; i++) {
        Slot *s = &g_slots[i];
        if (s->out_active && s->replay_up_due_ms > 0) {
            int64_t rem = s->replay_up_due_ms - now;
            int r = rem <= 0 ? 0 : (int)rem;
            if (best < 0 || r < best)
                best = r;
        }
        if (s->state == SLOT_PENDING && s->raw_active) {
            int64_t due = s->down_ms + PENDING_SWIPE_TIMEOUT_MS + 5;
            int64_t rem = due - now;
            int r = rem <= 0 ? 0 : (int)rem;
            if (best < 0 || r < best)
                best = r;
        }
    }
    return best;
}

static void handle_raw_events(void) {
    struct input_event evs[64];
    for (;;) {
        ssize_t n = read(g_raw_fd, evs, sizeof(evs));
        if (n < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK)
                return;
            /* Device disappeared */
            fprintf(stderr, "[tb-edge-guard] raw touch read error (%s), reopening\n",
                    strerror(errno));
            uinput_release_all();
            close(g_raw_fd);
            g_raw_fd = -1;
            g_grabbed = false;
            return;
        }
        if (n == 0)
            return;

        int count = (int)(n / (ssize_t)sizeof(struct input_event));
        for (int i = 0; i < count; i++) {
            const struct input_event *e = &evs[i];
            if (e->type == EV_ABS) {
                if (e->code == ABS_MT_SLOT) {
                    g_raw_cur_slot = clamp_i(e->value, 0, g_max_slot);
                } else {
                    Slot *s = &g_slots[g_raw_cur_slot];
                    switch (e->code) {
                        case ABS_MT_TRACKING_ID:
                            s->raw_tid = e->value;
                            s->raw_active = (e->value >= 0);
                            break;
                        case ABS_MT_POSITION_X:
                            s->x = clamp_i(e->value, 0, g_max_x);
                            break;
                        case ABS_MT_POSITION_Y:
                            s->y = clamp_i(e->value, 0, g_max_y);
                            break;
                        case ABS_MT_TOUCH_MAJOR:
                            s->major = e->value;
                            break;
                        case ABS_MT_PRESSURE:
                            s->pressure = e->value;
                            break;
                        default:
                            break;
                    }
                }
            } else if (e->type == EV_KEY) {
                /* Forward non-BTN_TOUCH keys (e.g. KEY_POWER gesture wake) directly */
                if (e->code != BTN_TOUCH) {
                    uinput_emit(EV_KEY, e->code, e->value);
                    uinput_emit(EV_SYN, SYN_REPORT, 0);
                }
            } else if (e->type == EV_SYN) {
                if (e->code == SYN_REPORT) {
                    process_syn_frame();
                } else if (e->code == SYN_DROPPED) {
                    fprintf(stderr, "[tb-edge-guard] SYN_DROPPED, resetting active slots\n");
                    uinput_release_all();
                }
            }
        }
    }
}

/* ---------- Unix socket IPC ---------- */

static int create_control_socket(void) {
    if (strcmp(g_opt_sock_path, SOCK_PATH) == 0) {
        mkdir(RUN_DIR, 0755);
        chmod(RUN_DIR, 0755);
    }
    unlink(g_opt_sock_path);

    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0)
        return -1;

    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", g_opt_sock_path);

    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        fprintf(stderr, "[tb-edge-guard] bind %s failed: %s\n", g_opt_sock_path, strerror(errno));
        close(fd);
        return -1;
    }
    chmod(g_opt_sock_path, 0666);
    if (listen(fd, 8) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static void send_state_reply(int fd) {
    char out[1024];
    int len = snprintf(
        out, sizeof(out),
        "{\"ok\":true,\"config\":{"
        "\"enabled\":%s,\"mode\":\"%s\",\"follow_rotation\":%s,"
        "\"independent_edges\":%s,\"left_mm\":%.1f,\"right_mm\":%.1f,"
        "\"top_mm\":%.1f,\"bottom_mm\":%.1f,\"palm_major\":%d,\"smart_tap_ms\":%d},"
        "\"runtime\":{"
        "\"device\":\"%s\",\"grabbed\":%s,\"transform\":%d,"
        "\"phys_w_mm\":%.1f,\"phys_h_mm\":%.1f,\"max_x\":%d,\"max_y\":%d,"
        "\"blocked_count\":%llu,\"accepted_count\":%llu}}\n",
        g_cfg.enabled ? "true" : "false",
        mode_to_str(g_cfg.mode),
        g_cfg.follow_rotation ? "true" : "false",
        g_cfg.independent_edges ? "true" : "false",
        g_cfg.left_mm, g_cfg.right_mm, g_cfg.top_mm, g_cfg.bottom_mm,
        g_cfg.palm_major, g_cfg.smart_tap_ms,
        g_raw_path, g_grabbed ? "true" : "false", g_transform,
        PHYS_W_MM, PHYS_H_MM, g_max_x, g_max_y,
        (unsigned long long)g_blocked_count,
        (unsigned long long)g_accepted_count);
    if (len > 0) {
        ssize_t w = send(fd, out, (size_t)len, MSG_DONTWAIT | MSG_NOSIGNAL);
        (void)w;
    }
}

static void handle_client_line(Client *c, const char *line) {
    char cmd[64] = {0};
    if (!json_get_string(line, "cmd", cmd, sizeof(cmd))) {
        const char *err = "{\"ok\":false,\"error\":\"missing cmd\"}\n";
        (void)send(c->fd, err, strlen(err), MSG_DONTWAIT | MSG_NOSIGNAL);
        return;
    }

    if (strcmp(cmd, "get_state") == 0) {
        send_state_reply(c->fd);
    } else if (strcmp(cmd, "set_config") == 0) {
        apply_config_json(line);
        save_config();
        send_state_reply(c->fd);
    } else if (strcmp(cmd, "set_transform") == 0) {
        double t = 0;
        if (json_get_double(line, "transform", &t)) {
            int nt = ((int)llround(t)) & 3;
            if (nt != g_transform) {
                g_transform = nt;
                fprintf(stderr, "[tb-edge-guard] transform -> %d\n", g_transform);
            }
        }
        send_state_reply(c->fd);
    } else if (strcmp(cmd, "reset_stats") == 0) {
        g_blocked_count = 0;
        g_accepted_count = 0;
        send_state_reply(c->fd);
    } else if (strcmp(cmd, "subscribe") == 0) {
        int active_mons = 0;
        for (int i = 0; i < MAX_CLIENTS; i++) {
            if (g_clients[i].fd >= 0 && g_clients[i].monitor)
                active_mons++;
        }
        if (active_mons < MAX_MONITORS) {
            c->monitor = true;
            send_state_reply(c->fd);
        } else {
            const char *err = "{\"ok\":false,\"error\":\"too many monitors\"}\n";
            (void)send(c->fd, err, strlen(err), MSG_DONTWAIT | MSG_NOSIGNAL);
        }
    } else {
        const char *err = "{\"ok\":false,\"error\":\"unknown cmd\"}\n";
        (void)send(c->fd, err, strlen(err), MSG_DONTWAIT | MSG_NOSIGNAL);
    }
}

static void accept_clients(void) {
    for (;;) {
        int cfd = accept4(g_sock_fd, NULL, NULL, SOCK_NONBLOCK | SOCK_CLOEXEC);
        if (cfd < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK)
                return;
            return;
        }
        int idx = -1;
        for (int i = 0; i < MAX_CLIENTS; i++) {
            if (g_clients[i].fd < 0) {
                idx = i;
                break;
            }
        }
        if (idx < 0) {
            close(cfd);
            continue;
        }
        g_clients[idx].fd = cfd;
        g_clients[idx].monitor = false;
        g_clients[idx].rlen = 0;
    }
}

static void read_client(Client *c) {
    for (;;) {
        if (c->rlen >= sizeof(c->rbuf) - 1) {
            c->rlen = 0;
        }
        ssize_t n = recv(c->fd, c->rbuf + c->rlen, sizeof(c->rbuf) - 1 - c->rlen, 0);
        if (n < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK)
                return;
            close(c->fd);
            c->fd = -1;
            c->monitor = false;
            return;
        }
        if (n == 0) {
            close(c->fd);
            c->fd = -1;
            c->monitor = false;
            return;
        }
        c->rlen += (size_t)n;
        c->rbuf[c->rlen] = '\0';

        char *nl;
        while ((nl = strchr(c->rbuf, '\n')) != NULL) {
            *nl = '\0';
            handle_client_line(c, c->rbuf);
            size_t rest = c->rlen - (size_t)(nl - c->rbuf + 1);
            memmove(c->rbuf, nl + 1, rest);
            c->rlen = rest;
            c->rbuf[c->rlen] = '\0';
        }
    }
}

/* ---------- Main ---------- */

int main(int argc, char **argv) {
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--device") == 0 && i + 1 < argc) {
            g_opt_raw_name = argv[++i];
        } else if (strcmp(argv[i], "--virt-name") == 0 && i + 1 < argc) {
            g_opt_virt_name = argv[++i];
        } else if (strcmp(argv[i], "--config") == 0 && i + 1 < argc) {
            g_opt_config_path = argv[++i];
        } else if (strcmp(argv[i], "--sock") == 0 && i + 1 < argc) {
            g_opt_sock_path = argv[++i];
        }
    }

    signal(SIGTERM, on_signal);
    signal(SIGINT, on_signal);
    signal(SIGPIPE, SIG_IGN);

    for (int i = 0; i < MAX_CLIENTS; i++)
        g_clients[i].fd = -1;

    load_config();
    save_config(); /* ensure default config file exists */

    g_sock_fd = create_control_socket();
    if (g_sock_fd < 0) {
        fprintf(stderr, "[tb-edge-guard] failed to create control socket\n");
        return 1;
    }

    /* Wait briefly for physical touchscreen if booting right after tb-touch-check */
    for (int tries = 0; tries < 20 && !g_stop; tries++) {
        g_raw_fd = find_and_open_raw_touch();
        if (g_raw_fd >= 0)
            break;
        usleep(250000);
    }

    g_uinput_fd = create_uinput_device();
    if (g_uinput_fd < 0) {
        if (g_raw_fd >= 0) {
            ioctl(g_raw_fd, EVIOCGRAB, 0);
            close(g_raw_fd);
        }
        close(g_sock_fd);
        unlink(g_opt_sock_path);
        return 1;
    }

    fprintf(stderr,
            "[tb-edge-guard] started (enabled=%d mode=%s L=%.1f R=%.1f T=%.1f B=%.1f)\n",
            g_cfg.enabled, mode_to_str(g_cfg.mode),
            g_cfg.left_mm, g_cfg.right_mm, g_cfg.top_mm, g_cfg.bottom_mm);

    while (!g_stop) {
        struct pollfd pfds[2 + MAX_CLIENTS];
        int client_map[MAX_CLIENTS];
        int nfds = 0;

        pfds[nfds].fd = g_sock_fd;
        pfds[nfds].events = POLLIN;
        nfds++;

        int raw_pfd_idx = -1;
        if (g_raw_fd >= 0) {
            raw_pfd_idx = nfds;
            pfds[nfds].fd = g_raw_fd;
            pfds[nfds].events = POLLIN;
            nfds++;
        }

        int first_client_pfd = nfds;
        int nclients = 0;
        for (int i = 0; i < MAX_CLIENTS; i++) {
            if (g_clients[i].fd >= 0) {
                pfds[nfds].fd = g_clients[i].fd;
                pfds[nfds].events = POLLIN;
                client_map[nclients++] = i;
                nfds++;
            }
        }

        int timeout = compute_poll_timeout_ms();
        if (g_raw_fd < 0 && (timeout < 0 || timeout > 1000))
            timeout = 1000;

        int r = poll(pfds, (nfds_t)nfds, timeout);
        if (r < 0) {
            if (errno == EINTR)
                continue;
            break;
        }

        if (r > 0) {
            if (pfds[0].revents & POLLIN)
                accept_clients();

            if (raw_pfd_idx >= 0 && (pfds[raw_pfd_idx].revents & (POLLIN | POLLHUP | POLLERR)))
                handle_raw_events();

            for (int c = 0; c < nclients; c++) {
                int p = first_client_pfd + c;
                if (pfds[p].revents & (POLLIN | POLLHUP | POLLERR)) {
                    read_client(&g_clients[client_map[c]]);
                }
            }
        }

        check_timers();

        if (g_raw_fd < 0 && !g_stop) {
            g_raw_fd = find_and_open_raw_touch();
        }
    }

    fprintf(stderr, "[tb-edge-guard] shutting down cleanly\n");
    uinput_release_all();
    if (g_uinput_fd >= 0) {
        ioctl(g_uinput_fd, UI_DEV_DESTROY);
        close(g_uinput_fd);
    }
    if (g_raw_fd >= 0) {
        ioctl(g_raw_fd, EVIOCGRAB, 0);
        close(g_raw_fd);
    }
    for (int i = 0; i < MAX_CLIENTS; i++) {
        if (g_clients[i].fd >= 0)
            close(g_clients[i].fd);
    }
    if (g_sock_fd >= 0)
        close(g_sock_fd);
    unlink(g_opt_sock_path);
    return 0;
}
