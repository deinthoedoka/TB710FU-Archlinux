/*
 * TB710FU Edge Mistouch Guard Settings integration for GNOME Control Center
 * (GTK4 + Libadwaita + json-glib).
 *
 * Loaded via LD_PRELOAD from /usr/local/bin/gnome-control-center wrapper
 * (chains cleanly alongside libtb-settings-face.so via RTLD_NEXT).
 *
 * Watches for CcDisplayPanel ("Settings -> Displays") and injects a native
 * AdwPreferencesGroup for configuring edge mistouch rejection via
 * /run/tb-edge-guard/control.sock, including:
 *   - Master toggle, 3 filtering modes, follow-rotation toggle
 *   - Symmetric (Left/Right + Top/Bottom) or independent 4-edge mm sliders
 *   - Quick presets (Narrow / Medium / Wide / Heavy grip)
 *   - Live proportional tablet preview diagram
 *   - Fullscreen 1:1 physical-scale live calibration & touch visualizer
 */

#define _GNU_SOURCE
#include <adwaita.h>
#include <cairo.h>
#include <dlfcn.h>
#include <gio/gio.h>
#include <gio/gunixsocketaddress.h>
#include <gtk/gtk.h>
#include <json-glib/json-glib.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define EDGE_INJECT_KEY "tb-edge-guard-injected"
#define EDGE_SOCK_PATH "/run/tb-edge-guard/control.sock"

#define PHYS_W_MM 239.0
#define PHYS_H_MM 149.4
#define MAX_VISUAL_SLOTS 16

typedef struct _EdgeSettingsUI EdgeSettingsUI;
typedef struct _CalibOverlay CalibOverlay;

typedef struct {
    bool enabled;
    int mode_idx; /* 0=block_tap, 1=strict, 2=smart */
    bool follow_rotation;
    bool independent_edges;
    double left_mm;
    double right_mm;
    double top_mm;
    double bottom_mm;

    /* Runtime info from daemon */
    bool connected;
    bool grabbed;
    int transform;
    double phys_w_mm;
    double phys_h_mm;
    uint64_t blocked_count;
    uint64_t accepted_count;
} EdgeState;

typedef struct {
    bool active;
    int state; /* 0=up, 1=accepted, 2=pending, 3=rejected */
    double nx; /* normalized 0..1 in current screen orientation */
    double ny;
    int major;
    int64_t last_ms;
} VisualTouch;

struct _CalibOverlay {
    EdgeSettingsUI *ui;
    GtkWindow *win;
    GtkDrawingArea *canvas;
    GtkLabel *stats_label;
    GtkLabel *lr_val_label;
    GtkLabel *tb_val_label;
    GtkScale *lr_scale;
    GtkScale *tb_scale;
    GtkToggleButton *mode_btns[3];
    bool syncing;
    bool closed;

    GCancellable *cancel;
    GSocketConnection *conn;
    GDataInputStream *din;
    guint anim_timer_id;

    VisualTouch touches[MAX_VISUAL_SLOTS];
};

struct _EdgeSettingsUI {
    GtkWidget *display_panel;
    AdwPreferencesPage *pref_page;
    AdwPreferencesGroup *main_group;

    AdwSwitchRow *enabled_row;
    GtkDrawingArea *preview_area;
    AdwComboRow *mode_row;
    AdwSwitchRow *rotate_row;
    AdwSwitchRow *indep_row;

    /* Paired sliders (shown when independent_edges == false) */
    GtkWidget *lr_row;
    GtkScale *lr_scale;
    GtkLabel *lr_val;

    GtkWidget *tb_row;
    GtkScale *tb_scale;
    GtkLabel *tb_val;

    /* Independent 4-edge sliders (shown when independent_edges == true) */
    GtkWidget *left_row;
    GtkScale *left_scale;
    GtkLabel *left_val;

    GtkWidget *right_row;
    GtkScale *right_scale;
    GtkLabel *right_val;

    GtkWidget *top_row;
    GtkScale *top_scale;
    GtkLabel *top_val;

    GtkWidget *bottom_row;
    GtkScale *bottom_scale;
    GtkLabel *bottom_val;

    GtkWidget *preset_row;
    AdwActionRow *calib_row;

    EdgeState st;
    bool syncing_ui;
    bool alive;
    guint save_debounce_id;
    guint poll_timer_id;

    CalibOverlay *calib;
};

static const char *MODE_KEYS[3] = {"block_tap", "strict", "smart"};

static const char *mode_subtitle(int idx) {
    switch (idx) {
        case 1:
            return "完全屏蔽误触区起始的一切触控（含边缘向内滑动）";
        case 2:
            return "拦截握持、大面积手掌与多指搭边，允许单指快速轻点与向内滑动";
        case 0:
        default:
            return "拦截误触区内的点击与握持，允许从边缘向屏幕内滑动";
    }
}

static const char *mode_short_label(int idx) {
    switch (idx) {
        case 1:
            return "严格屏蔽";
        case 2:
            return "智能放行";
        case 0:
        default:
            return "标准屏蔽";
    }
}

static int mode_str_to_idx(const char *s) {
    if (!s)
        return 0;
    if (g_strcmp0(s, "strict") == 0)
        return 1;
    if (g_strcmp0(s, "smart") == 0)
        return 2;
    return 0;
}

static int64_t monotonic_ms(void) {
    return g_get_monotonic_time() / 1000;
}

/* ---------- Async one-shot JSON socket helper ---------- */

typedef void (*JsonReplyCb)(JsonObject *root, const char *err, gpointer user_data);

typedef struct {
    char *payload;
    JsonReplyCb cb;
    gpointer user_data;
    GSocketConnection *conn;
} OneShotReq;

static void oneshot_free(OneShotReq *r) {
    if (!r)
        return;
    if (r->conn) {
        g_io_stream_close(G_IO_STREAM(r->conn), NULL, NULL);
        g_object_unref(r->conn);
    }
    g_free(r->payload);
    g_free(r);
}

static void oneshot_on_line(GObject *src, GAsyncResult *res, gpointer user_data) {
    OneShotReq *r = (OneShotReq *)user_data;
    g_autoptr(GError) err = NULL;
    gsize len = 0;
    g_autofree char *line = g_data_input_stream_read_line_finish_utf8(
        G_DATA_INPUT_STREAM(src), res, &len, &err);

    if (!line) {
        if (r->cb)
            r->cb(NULL, err ? err->message : "连接已断开", r->user_data);
        oneshot_free(r);
        return;
    }

    g_autoptr(JsonParser) parser = json_parser_new();
    if (!json_parser_load_from_data(parser, line, (gssize)len, &err)) {
        if (r->cb)
            r->cb(NULL, err ? err->message : "JSON 解析失败", r->user_data);
        oneshot_free(r);
        return;
    }

    JsonNode *node = json_parser_get_root(parser);
    JsonObject *obj =
        (node && JSON_NODE_HOLDS_OBJECT(node)) ? json_node_get_object(node) : NULL;
    if (r->cb)
        r->cb(obj, obj ? NULL : "无效响应", r->user_data);
    oneshot_free(r);
}

static void oneshot_on_connected(GObject *src, GAsyncResult *res, gpointer user_data) {
    OneShotReq *r = (OneShotReq *)user_data;
    g_autoptr(GError) err = NULL;
    r->conn = g_socket_client_connect_finish(G_SOCKET_CLIENT(src), res, &err);
    if (!r->conn) {
        if (r->cb)
            r->cb(NULL, err ? err->message : "无法连接到边缘防误触服务", r->user_data);
        oneshot_free(r);
        return;
    }

    GOutputStream *out = g_io_stream_get_output_stream(G_IO_STREAM(r->conn));
    if (!g_output_stream_write_all(out, r->payload, strlen(r->payload), NULL, NULL, &err)) {
        if (r->cb)
            r->cb(NULL, err ? err->message : "发送配置失败", r->user_data);
        oneshot_free(r);
        return;
    }

    g_autoptr(GDataInputStream) din =
        g_data_input_stream_new(g_io_stream_get_input_stream(G_IO_STREAM(r->conn)));
    g_data_input_stream_read_line_async(din, G_PRIORITY_DEFAULT, NULL, oneshot_on_line, r);
}

static void send_json_request(const char *json_line, JsonReplyCb cb, gpointer user_data) {
    OneShotReq *r = g_new0(OneShotReq, 1);
    r->payload = g_strdup(json_line);
    r->cb = cb;
    r->user_data = user_data;

    g_autoptr(GSocketClient) client = g_socket_client_new();
    g_autoptr(GSocketAddress) addr = g_unix_socket_address_new(EDGE_SOCK_PATH);
    g_socket_client_connect_async(client, G_SOCKET_CONNECTABLE(addr), NULL, oneshot_on_connected, r);
}

/* ---------- Forward declarations ---------- */

static void apply_state_to_ui(EdgeSettingsUI *ui);
static void schedule_push_config(EdgeSettingsUI *ui);
static void push_config_now(EdgeSettingsUI *ui);
static void open_calibration_overlay(EdgeSettingsUI *ui);
static void close_calibration_overlay(CalibOverlay *c);

/* ---------- Helpers ---------- */

static void format_mm_label(GtkLabel *lbl, double mm) {
    if (!lbl)
        return;
    if (mm <= 0.05) {
        gtk_label_set_text(lbl, "关闭");
    } else {
        int lpx = (int)llround(mm * (1600.0 / PHYS_W_MM));
        g_autofree char *txt = g_strdup_printf("%.0f mm (≈%d px)", mm, lpx);
        gtk_label_set_text(lbl, txt);
    }
}

static void parse_state_into(EdgeState *st, JsonObject *root) {
    st->connected = true;
    if (json_object_has_member(root, "config")) {
        JsonObject *cfg = json_object_get_object_member(root, "config");
        if (cfg) {
            if (json_object_has_member(cfg, "enabled"))
                st->enabled = json_object_get_boolean_member(cfg, "enabled");
            if (json_object_has_member(cfg, "mode"))
                st->mode_idx = mode_str_to_idx(json_object_get_string_member(cfg, "mode"));
            if (json_object_has_member(cfg, "follow_rotation"))
                st->follow_rotation = json_object_get_boolean_member(cfg, "follow_rotation");
            if (json_object_has_member(cfg, "independent_edges"))
                st->independent_edges = json_object_get_boolean_member(cfg, "independent_edges");
            if (json_object_has_member(cfg, "left_mm"))
                st->left_mm = json_object_get_double_member(cfg, "left_mm");
            if (json_object_has_member(cfg, "right_mm"))
                st->right_mm = json_object_get_double_member(cfg, "right_mm");
            if (json_object_has_member(cfg, "top_mm"))
                st->top_mm = json_object_get_double_member(cfg, "top_mm");
            if (json_object_has_member(cfg, "bottom_mm"))
                st->bottom_mm = json_object_get_double_member(cfg, "bottom_mm");
        }
    }
    if (json_object_has_member(root, "runtime")) {
        JsonObject *rt = json_object_get_object_member(root, "runtime");
        if (rt) {
            if (json_object_has_member(rt, "grabbed"))
                st->grabbed = json_object_get_boolean_member(rt, "grabbed");
            if (json_object_has_member(rt, "transform"))
                st->transform = (int)json_object_get_int_member(rt, "transform");
            if (json_object_has_member(rt, "phys_w_mm"))
                st->phys_w_mm = json_object_get_double_member(rt, "phys_w_mm");
            if (json_object_has_member(rt, "phys_h_mm"))
                st->phys_h_mm = json_object_get_double_member(rt, "phys_h_mm");
            if (json_object_has_member(rt, "blocked_count"))
                st->blocked_count = (uint64_t)json_object_get_int_member(rt, "blocked_count");
            if (json_object_has_member(rt, "accepted_count"))
                st->accepted_count = (uint64_t)json_object_get_int_member(rt, "accepted_count");
        }
    }
    if (st->phys_w_mm <= 10.0)
        st->phys_w_mm = PHYS_W_MM;
    if (st->phys_h_mm <= 10.0)
        st->phys_h_mm = PHYS_H_MM;
}

static void effective_edges(const EdgeState *st, double *l, double *r, double *t, double *b) {
    *l = st->left_mm;
    *r = st->independent_edges ? st->right_mm : st->left_mm;
    *t = st->top_mm;
    *b = st->independent_edges ? st->bottom_mm : st->top_mm;
}

/* ---------- Embedded Tablet Diagram Drawing ---------- */

static void draw_rounded_rect(cairo_t *cr, double x, double y, double w, double h, double rad) {
    if (rad > w / 2.0)
        rad = w / 2.0;
    if (rad > h / 2.0)
        rad = h / 2.0;
    cairo_new_sub_path(cr);
    cairo_arc(cr, x + w - rad, y + rad, rad, -G_PI / 2.0, 0);
    cairo_arc(cr, x + w - rad, y + h - rad, rad, 0, G_PI / 2.0);
    cairo_arc(cr, x + rad, y + h - rad, rad, G_PI / 2.0, G_PI);
    cairo_arc(cr, x + rad, y + rad, rad, G_PI, 3.0 * G_PI / 2.0);
    cairo_close_path(cr);
}

static void draw_tablet_preview(GtkDrawingArea *area, cairo_t *cr, int width, int height,
                                gpointer user_data) {
    (void)area;
    EdgeSettingsUI *ui = (EdgeSettingsUI *)user_data;
    const EdgeState *st = &ui->st;

    bool portrait = st->follow_rotation && ((st->transform & 1) == 1);
    double screen_w_mm = portrait ? st->phys_h_mm : st->phys_w_mm;
    double screen_h_mm = portrait ? st->phys_w_mm : st->phys_h_mm;
    if (screen_w_mm <= 10.0)
        screen_w_mm = PHYS_W_MM;
    if (screen_h_mm <= 10.0)
        screen_h_mm = PHYS_H_MM;

    double pad = 16.0;
    double avail_w = width - pad * 2.0;
    double avail_h = height - pad * 2.0;
    double scale = fmin(avail_w / screen_w_mm, avail_h / screen_h_mm);
    double rw = screen_w_mm * scale;
    double rh = screen_h_mm * scale;
    double rx = (width - rw) / 2.0;
    double ry = (height - rh) / 2.0;

    /* Outer tablet bezel */
    double bezel = 6.0;
    draw_rounded_rect(cr, rx - bezel, ry - bezel, rw + bezel * 2.0, rh + bezel * 2.0, 12.0);
    cairo_set_source_rgba(cr, 0.14, 0.15, 0.17, 1.0);
    cairo_fill_preserve(cr);
    cairo_set_source_rgba(cr, 0.45, 0.48, 0.52, 0.55);
    cairo_set_line_width(cr, 1.2);
    cairo_stroke(cr);

    /* Screen interior clip */
    cairo_save(cr);
    draw_rounded_rect(cr, rx, ry, rw, rh, 6.0);
    cairo_clip_preserve(cr);
    cairo_set_source_rgba(cr, 0.19, 0.22, 0.27, 1.0);
    cairo_fill(cr);

    /* Subtle top bar & left dock hint so user sees UI reference */
    cairo_set_source_rgba(cr, 0.08, 0.09, 0.11, 0.55);
    cairo_rectangle(cr, rx, ry, rw, 5.0);
    cairo_fill(cr);

    double dock_w = (48.0 / 1600.0) * (st->phys_w_mm * scale);
    cairo_set_source_rgba(cr, 0.55, 0.65, 0.80, 0.22);
    cairo_rectangle(cr, rx, ry + 5.0, dock_w, rh - 5.0);
    cairo_fill(cr);

    /* Edge rejection zones */
    double l_mm, r_mm, t_mm, b_mm;
    effective_edges(st, &l_mm, &r_mm, &t_mm, &b_mm);

    if (st->enabled) {
        double lw = l_mm * scale;
        double rw_edge = r_mm * scale;
        double th = t_mm * scale;
        double bh = b_mm * scale;

        double red = (st->mode_idx == 1) ? 0.92 : (st->mode_idx == 2 ? 0.22 : 0.90);
        double grn = (st->mode_idx == 1) ? 0.24 : (st->mode_idx == 2 ? 0.58 : 0.40);
        double blu = (st->mode_idx == 1) ? 0.24 : (st->mode_idx == 2 ? 0.92 : 0.28);

        cairo_set_source_rgba(cr, red, grn, blu, 0.45);
        if (lw > 0.5)
            cairo_rectangle(cr, rx, ry, lw, rh);
        if (rw_edge > 0.5)
            cairo_rectangle(cr, rx + rw - rw_edge, ry, rw_edge, rh);
        if (th > 0.5)
            cairo_rectangle(cr, rx, ry, rw, th);
        if (bh > 0.5)
            cairo_rectangle(cr, rx, ry + rh - bh, rw, bh);
        cairo_fill(cr);

        /* Crisp boundary dashed lines */
        cairo_set_source_rgba(cr, red, grn, blu, 0.92);
        cairo_set_line_width(cr, 1.4);
        double dashes[] = {4.0, 3.0};
        cairo_set_dash(cr, dashes, 2, 0.0);
        if (lw > 0.5) {
            cairo_move_to(cr, rx + lw, ry);
            cairo_line_to(cr, rx + lw, ry + rh);
        }
        if (rw_edge > 0.5) {
            cairo_move_to(cr, rx + rw - rw_edge, ry);
            cairo_line_to(cr, rx + rw - rw_edge, ry + rh);
        }
        if (th > 0.5) {
            cairo_move_to(cr, rx, ry + th);
            cairo_line_to(cr, rx + rw, ry + th);
        }
        if (bh > 0.5) {
            cairo_move_to(cr, rx, ry + rh - bh);
            cairo_line_to(cr, rx + rw, ry + rh - bh);
        }
        cairo_stroke(cr);
        cairo_set_dash(cr, NULL, 0, 0.0);
    }

    /* Center caption */
    cairo_select_font_face(cr, "Sans", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);
    cairo_set_font_size(cr, 11.5);
    g_autofree char *center_txt = NULL;
    if (!st->enabled) {
        center_txt = g_strdup("边缘防误触已关闭");
    } else if (st->independent_edges) {
        center_txt = g_strdup_printf("左 %.0f / 右 %.0f / 上 %.0f / 下 %.0f mm",
                                     l_mm, r_mm, t_mm, b_mm);
    } else {
        center_txt = g_strdup_printf("%s · 左右 %.0f mm · 上下 %.0f mm",
                                     portrait ? "竖屏" : "横屏", l_mm, t_mm);
    }
    cairo_text_extents_t ext;
    cairo_text_extents(cr, center_txt, &ext);
    cairo_set_source_rgba(cr, 0.93, 0.95, 0.98, st->enabled ? 0.92 : 0.55);
    cairo_move_to(cr, rx + (rw - ext.width) / 2.0 - ext.x_bearing,
                  ry + (rh - ext.height) / 2.0 - ext.y_bearing);
    cairo_show_text(cr, center_txt);

    cairo_restore(cr);
}

/* ---------- Fullscreen 1:1 Calibration & Touch Visualizer ---------- */

static void calib_update_stats_label(CalibOverlay *c) {
    if (!c || c->closed || !c->stats_label)
        return;
    const EdgeState *st = &c->ui->st;
    g_autofree char *txt = g_strdup_printf(
        "已拦截误触：%llu 次   ·   正常触控：%llu 次",
        (unsigned long long)st->blocked_count,
        (unsigned long long)st->accepted_count);
    gtk_label_set_text(c->stats_label, txt);
}

static void calib_sync_controls(CalibOverlay *c) {
    if (!c || c->closed)
        return;
    c->syncing = true;
    const EdgeState *st = &c->ui->st;
    if (c->lr_scale)
        gtk_range_set_value(GTK_RANGE(c->lr_scale), st->left_mm);
    if (c->tb_scale)
        gtk_range_set_value(GTK_RANGE(c->tb_scale), st->top_mm);
    format_mm_label(c->lr_val_label, st->left_mm);
    format_mm_label(c->tb_val_label, st->top_mm);
    for (int i = 0; i < 3; i++) {
        if (c->mode_btns[i])
            gtk_toggle_button_set_active(c->mode_btns[i], st->mode_idx == i);
    }
    calib_update_stats_label(c);
    c->syncing = false;
    if (c->canvas)
        gtk_widget_queue_draw(GTK_WIDGET(c->canvas));
}

static void calib_draw(GtkDrawingArea *area, cairo_t *cr, int width, int height,
                       gpointer user_data) {
    (void)area;
    CalibOverlay *c = (CalibOverlay *)user_data;
    if (!c || c->closed)
        return;

    const EdgeState *st = &c->ui->st;
    bool portrait = (height > width);
    double w_mm = portrait ? st->phys_h_mm : st->phys_w_mm;
    double h_mm = portrait ? st->phys_w_mm : st->phys_h_mm;
    if (w_mm <= 10.0)
        w_mm = portrait ? PHYS_H_MM : PHYS_W_MM;
    if (h_mm <= 10.0)
        h_mm = portrait ? PHYS_W_MM : PHYS_H_MM;

    double px_per_mm_x = (double)width / w_mm;
    double px_per_mm_y = (double)height / h_mm;

    /* Dark slate full-screen canvas */
    cairo_set_source_rgba(cr, 0.08, 0.09, 0.12, 1.0);
    cairo_paint(cr);

    /* Subtle 10mm reference grid */
    cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.045);
    cairo_set_line_width(cr, 1.0);
    for (double mm = 10.0; mm < w_mm; mm += 10.0) {
        double x = mm * px_per_mm_x;
        cairo_move_to(cr, x, 0);
        cairo_line_to(cr, x, height);
    }
    for (double mm = 10.0; mm < h_mm; mm += 10.0) {
        double y = mm * px_per_mm_y;
        cairo_move_to(cr, 0, y);
        cairo_line_to(cr, width, y);
    }
    cairo_stroke(cr);

    /* True 1:1 physical-scale edge rejection zones */
    double l_mm, r_mm, t_mm, b_mm;
    effective_edges(st, &l_mm, &r_mm, &t_mm, &b_mm);

    if (st->enabled) {
        double lw = l_mm * px_per_mm_x;
        double rw = r_mm * px_per_mm_x;
        double th = t_mm * px_per_mm_y;
        double bh = b_mm * px_per_mm_y;

        double red = (st->mode_idx == 1) ? 0.94 : (st->mode_idx == 2 ? 0.25 : 0.92);
        double grn = (st->mode_idx == 1) ? 0.24 : (st->mode_idx == 2 ? 0.62 : 0.42);
        double blu = (st->mode_idx == 1) ? 0.24 : (st->mode_idx == 2 ? 0.96 : 0.28);

        cairo_set_source_rgba(cr, red, grn, blu, 0.30);
        if (lw > 0.5)
            cairo_rectangle(cr, 0, 0, lw, height);
        if (rw > 0.5)
            cairo_rectangle(cr, width - rw, 0, rw, height);
        if (th > 0.5)
            cairo_rectangle(cr, 0, 0, width, th);
        if (bh > 0.5)
            cairo_rectangle(cr, 0, height - bh, width, bh);
        cairo_fill(cr);

        /* Crisp boundary lines + mm labels */
        cairo_set_source_rgba(cr, red, grn, blu, 0.95);
        cairo_set_line_width(cr, 2.5);
        double dashes[] = {8.0, 6.0};
        cairo_set_dash(cr, dashes, 2, 0.0);
        if (lw > 0.5) {
            cairo_move_to(cr, lw, 0);
            cairo_line_to(cr, lw, height);
        }
        if (rw > 0.5) {
            cairo_move_to(cr, width - rw, 0);
            cairo_line_to(cr, width - rw, height);
        }
        if (th > 0.5) {
            cairo_move_to(cr, 0, th);
            cairo_line_to(cr, width, th);
        }
        if (bh > 0.5) {
            cairo_move_to(cr, 0, height - bh);
            cairo_line_to(cr, width, height - bh);
        }
        cairo_stroke(cr);
        cairo_set_dash(cr, NULL, 0, 0.0);

        /* Dimension badges */
        cairo_select_font_face(cr, "Sans", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);
        cairo_set_font_size(cr, 15.0);
        cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.92);
        if (lw > 0.5) {
            g_autofree char *s = g_strdup_printf("左 %.0f mm", l_mm);
            cairo_move_to(cr, lw + 10.0, height * 0.5);
            cairo_show_text(cr, s);
        }
        if (rw > 0.5) {
            g_autofree char *s = g_strdup_printf("右 %.0f mm", r_mm);
            cairo_text_extents_t ext;
            cairo_text_extents(cr, s, &ext);
            cairo_move_to(cr, width - rw - ext.width - 12.0, height * 0.5);
            cairo_show_text(cr, s);
        }
        if (th > 0.5) {
            g_autofree char *s = g_strdup_printf("上 %.0f mm", t_mm);
            cairo_move_to(cr, width * 0.5 - 32.0, th + 24.0);
            cairo_show_text(cr, s);
        }
        if (bh > 0.5) {
            g_autofree char *s = g_strdup_printf("下 %.0f mm", b_mm);
            cairo_move_to(cr, width * 0.5 - 32.0, height - bh - 12.0);
            cairo_show_text(cr, s);
        }
    }

    /* Live touch indicators (from tb-edge-guard monitor stream) */
    int64_t now = monotonic_ms();
    for (int i = 0; i < MAX_VISUAL_SLOTS; i++) {
        VisualTouch *vt = &c->touches[i];
        if (vt->last_ms == 0)
            continue;
        int64_t age = now - vt->last_ms;
        if (!vt->active && age > 700)
            continue;

        double alpha = vt->active ? 1.0 : fmax(0.0, 1.0 - (double)age / 700.0);
        double tx = vt->nx * width;
        double ty = vt->ny * height;

        double r = 0.22, g = 0.85, b = 0.48;
        const char *tag = "正常触控";
        if (vt->state == 3) {
            r = 0.96; g = 0.25; b = 0.28;
            tag = "已拦截";
        } else if (vt->state == 2) {
            r = 0.98; g = 0.72; b = 0.20;
            tag = "判定中";
        }

        double radius = 26.0 + fmin(28.0, vt->major * 0.35);
        cairo_set_source_rgba(cr, r, g, b, 0.28 * alpha);
        cairo_arc(cr, tx, ty, radius, 0, 2.0 * G_PI);
        cairo_fill(cr);

        cairo_set_source_rgba(cr, r, g, b, 0.95 * alpha);
        cairo_set_line_width(cr, 3.0);
        cairo_arc(cr, tx, ty, radius, 0, 2.0 * G_PI);
        cairo_stroke(cr);

        cairo_select_font_face(cr, "Sans", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);
        cairo_set_font_size(cr, 13.0);
        g_autofree char *lbl = g_strdup_printf("%s (面积:%d)", tag, vt->major);
        cairo_text_extents_t ext;
        cairo_text_extents(cr, lbl, &ext);
        double lx = tx - ext.width / 2.0;
        double ly = ty - radius - 10.0;
        if (lx < 12.0)
            lx = 12.0;
        if (lx + ext.width > width - 12.0)
            lx = width - ext.width - 12.0;
        if (ly < 24.0)
            ly = ty + radius + 22.0;
        cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.95 * alpha);
        cairo_move_to(cr, lx, ly);
        cairo_show_text(cr, lbl);
    }
}

static gboolean calib_anim_tick(gpointer user_data) {
    CalibOverlay *c = (CalibOverlay *)user_data;
    if (!c || c->closed)
        return G_SOURCE_REMOVE;
    if (c->canvas)
        gtk_widget_queue_draw(GTK_WIDGET(c->canvas));
    return G_SOURCE_CONTINUE;
}

static void calib_read_next_line(CalibOverlay *c);

static void calib_on_line(GObject *src, GAsyncResult *res, gpointer user_data) {
    CalibOverlay *c = (CalibOverlay *)user_data;
    g_autoptr(GError) err = NULL;
    gsize len = 0;
    g_autofree char *line = g_data_input_stream_read_line_finish_utf8(
        G_DATA_INPUT_STREAM(src), res, &len, &err);

    if (c->closed || !line)
        return;

    g_autoptr(JsonParser) parser = json_parser_new();
    if (json_parser_load_from_data(parser, line, (gssize)len, NULL)) {
        JsonNode *root_node = json_parser_get_root(parser);
        if (root_node && JSON_NODE_HOLDS_OBJECT(root_node)) {
            JsonObject *obj = json_node_get_object(root_node);
            if (json_object_has_member(obj, "ev") &&
                g_strcmp0(json_object_get_string_member(obj, "ev"), "touch") == 0) {
                int slot = (int)json_object_get_int_member(obj, "slot");
                const char *st_s = json_object_get_string_member(obj, "state");
                double sx = (double)json_object_get_int_member(obj, "sx");
                double sy = (double)json_object_get_int_member(obj, "sy");
                double sw = (double)json_object_get_int_member(obj, "sw");
                double sh = (double)json_object_get_int_member(obj, "sh");
                int major = (int)json_object_get_int_member(obj, "major");
                if (json_object_has_member(obj, "blocked"))
                    c->ui->st.blocked_count = (uint64_t)json_object_get_int_member(obj, "blocked");
                if (json_object_has_member(obj, "accepted"))
                    c->ui->st.accepted_count = (uint64_t)json_object_get_int_member(obj, "accepted");

                if (slot >= 0 && slot < MAX_VISUAL_SLOTS && sw > 1.0 && sh > 1.0) {
                    VisualTouch *vt = &c->touches[slot];
                    vt->nx = sx / sw;
                    vt->ny = sy / sh;
                    vt->last_ms = monotonic_ms();
                    if (g_strcmp0(st_s, "up") == 0) {
                        vt->active = false;
                    } else {
                        vt->active = true;
                        vt->major = major;
                        if (g_strcmp0(st_s, "rejected") == 0)
                            vt->state = 3;
                        else if (g_strcmp0(st_s, "pending") == 0)
                            vt->state = 2;
                        else
                            vt->state = 1;
                    }
                }
                calib_update_stats_label(c);
                if (c->canvas)
                    gtk_widget_queue_draw(GTK_WIDGET(c->canvas));
            }
        }
    }

    calib_read_next_line(c);
}

static void calib_read_next_line(CalibOverlay *c) {
    if (!c || c->closed || !c->din)
        return;
    g_data_input_stream_read_line_async(c->din, G_PRIORITY_DEFAULT, c->cancel, calib_on_line, c);
}

static void calib_on_connected(GObject *src, GAsyncResult *res, gpointer user_data) {
    CalibOverlay *c = (CalibOverlay *)user_data;
    g_autoptr(GError) err = NULL;
    GSocketConnection *conn = g_socket_client_connect_finish(G_SOCKET_CLIENT(src), res, &err);
    if (!conn || c->closed) {
        if (conn)
            g_object_unref(conn);
        return;
    }
    c->conn = conn;
    GOutputStream *out = g_io_stream_get_output_stream(G_IO_STREAM(conn));
    const char *msg = "{\"cmd\":\"subscribe\"}\n";
    if (!g_output_stream_write_all(out, msg, strlen(msg), NULL, c->cancel, NULL))
        return;
    c->din = g_data_input_stream_new(g_io_stream_get_input_stream(G_IO_STREAM(conn)));
    calib_read_next_line(c);
}

static void calib_on_lr_changed(GtkRange *range, gpointer user_data) {
    CalibOverlay *c = (CalibOverlay *)user_data;
    if (!c || c->closed || c->syncing)
        return;
    double v = round(gtk_range_get_value(range));
    c->ui->st.left_mm = v;
    if (!c->ui->st.independent_edges)
        c->ui->st.right_mm = v;
    format_mm_label(c->lr_val_label, v);
    apply_state_to_ui(c->ui);
    schedule_push_config(c->ui);
    if (c->canvas)
        gtk_widget_queue_draw(GTK_WIDGET(c->canvas));
}

static void calib_on_tb_changed(GtkRange *range, gpointer user_data) {
    CalibOverlay *c = (CalibOverlay *)user_data;
    if (!c || c->closed || c->syncing)
        return;
    double v = round(gtk_range_get_value(range));
    c->ui->st.top_mm = v;
    if (!c->ui->st.independent_edges)
        c->ui->st.bottom_mm = v;
    format_mm_label(c->tb_val_label, v);
    apply_state_to_ui(c->ui);
    schedule_push_config(c->ui);
    if (c->canvas)
        gtk_widget_queue_draw(GTK_WIDGET(c->canvas));
}

static void calib_on_mode_toggled(GtkToggleButton *btn, gpointer user_data) {
    CalibOverlay *c = (CalibOverlay *)user_data;
    if (!c || c->closed || c->syncing || !gtk_toggle_button_get_active(btn))
        return;
    for (int i = 0; i < 3; i++) {
        if (c->mode_btns[i] == btn) {
            c->ui->st.mode_idx = i;
            apply_state_to_ui(c->ui);
            push_config_now(c->ui);
            if (c->canvas)
                gtk_widget_queue_draw(GTK_WIDGET(c->canvas));
            break;
        }
    }
}

static void close_calibration_overlay(CalibOverlay *c) {
    if (!c || c->closed)
        return;
    c->closed = true;
    if (c->anim_timer_id) {
        g_source_remove(c->anim_timer_id);
        c->anim_timer_id = 0;
    }
    if (c->cancel) {
        g_cancellable_cancel(c->cancel);
        g_clear_object(&c->cancel);
    }
    g_clear_object(&c->din);
    if (c->conn) {
        g_io_stream_close(G_IO_STREAM(c->conn), NULL, NULL);
        g_clear_object(&c->conn);
    }
    if (c->ui && c->ui->calib == c)
        c->ui->calib = NULL;
    if (c->win) {
        GtkWindow *w = c->win;
        c->win = NULL;
        gtk_window_destroy(w);
    }
    g_free(c);
}

static gboolean calib_on_close_req(GtkWindow *win, gpointer user_data) {
    (void)win;
    CalibOverlay *c = (CalibOverlay *)user_data;
    close_calibration_overlay(c);
    return TRUE;
}

static void calib_on_done_clicked(GtkButton *btn, gpointer user_data) {
    (void)btn;
    close_calibration_overlay((CalibOverlay *)user_data);
}

static gboolean calib_on_key_pressed(GtkEventControllerKey *ctrl, guint keyval, guint keycode,
                                     GdkModifierType state, gpointer user_data) {
    (void)ctrl;
    (void)keycode;
    (void)state;
    if (keyval == GDK_KEY_Escape) {
        close_calibration_overlay((CalibOverlay *)user_data);
        return TRUE;
    }
    return FALSE;
}

static void open_calibration_overlay(EdgeSettingsUI *ui) {
    if (!ui || !ui->alive)
        return;
    if (ui->calib) {
        if (ui->calib->win)
            gtk_window_present(ui->calib->win);
        return;
    }

    CalibOverlay *c = g_new0(CalibOverlay, 1);
    c->ui = ui;
    ui->calib = c;

    GtkWidget *win = gtk_window_new();
    gtk_window_set_title(GTK_WINDOW(win), "边缘防误触实时校准");
    gtk_window_set_modal(GTK_WINDOW(win), TRUE);
    GtkRoot *root = gtk_widget_get_root(ui->display_panel);
    if (GTK_IS_WINDOW(root))
        gtk_window_set_transient_for(GTK_WINDOW(win), GTK_WINDOW(root));
    c->win = GTK_WINDOW(win);

    GtkEventController *key_ctrl = gtk_event_controller_key_new();
    g_signal_connect(key_ctrl, "key-pressed", G_CALLBACK(calib_on_key_pressed), c);
    gtk_widget_add_controller(win, key_ctrl);

    GtkWidget *overlay = gtk_overlay_new();

    GtkWidget *canvas = gtk_drawing_area_new();
    gtk_widget_set_hexpand(canvas, TRUE);
    gtk_widget_set_vexpand(canvas, TRUE);
    gtk_drawing_area_set_draw_func(GTK_DRAWING_AREA(canvas), calib_draw, c, NULL);
    c->canvas = GTK_DRAWING_AREA(canvas);
    gtk_overlay_set_child(GTK_OVERLAY(overlay), canvas);

    /* Floating centered control card */
    GtkWidget *card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
    gtk_widget_add_css_class(card, "card");
    gtk_widget_set_halign(card, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(card, GTK_ALIGN_CENTER);
    gtk_widget_set_size_request(card, 430, -1);
    gtk_widget_set_margin_top(card, 24);
    gtk_widget_set_margin_bottom(card, 24);
    gtk_widget_set_margin_start(card, 24);
    gtk_widget_set_margin_end(card, 24);

    GtkWidget *inner = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
    gtk_widget_set_margin_top(inner, 20);
    gtk_widget_set_margin_bottom(inner, 20);
    gtk_widget_set_margin_start(inner, 22);
    gtk_widget_set_margin_end(inner, 22);

    GtkWidget *title = gtk_label_new("边缘防误触实时校准");
    gtk_widget_add_css_class(title, "title-2");
    gtk_box_append(GTK_BOX(inner), title);

    GtkWidget *hint = gtk_label_new(
        "双手自然握持平板边缘测试：红圈 = 已拦截误触，绿圈 = 正常触控。\n"
        "彩色斜纹区为实际 1:1 物理误触范围。");
    gtk_widget_add_css_class(hint, "dim-label");
    gtk_label_set_justify(GTK_LABEL(hint), GTK_JUSTIFY_CENTER);
    gtk_label_set_wrap(GTK_LABEL(hint), TRUE);
    gtk_box_append(GTK_BOX(inner), hint);

    GtkWidget *stats = gtk_label_new("");
    gtk_widget_add_css_class(stats, "caption");
    c->stats_label = GTK_LABEL(stats);
    gtk_box_append(GTK_BOX(inner), stats);

    /* Mode segmented buttons */
    GtkWidget *mode_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_add_css_class(mode_box, "linked");
    gtk_widget_set_halign(mode_box, GTK_ALIGN_CENTER);
    const char *mlbls[3] = {"标准屏蔽", "严格屏蔽", "智能放行"};
    for (int i = 0; i < 3; i++) {
        GtkWidget *tb = gtk_toggle_button_new_with_label(mlbls[i]);
        if (i > 0)
            gtk_toggle_button_set_group(GTK_TOGGLE_BUTTON(tb), c->mode_btns[0]);
        c->mode_btns[i] = GTK_TOGGLE_BUTTON(tb);
        g_signal_connect(tb, "toggled", G_CALLBACK(calib_on_mode_toggled), c);
        gtk_box_append(GTK_BOX(mode_box), tb);
    }
    gtk_box_append(GTK_BOX(inner), mode_box);

    /* Left/Right slider */
    GtkWidget *lr_hdr = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    GtkWidget *lr_t = gtk_label_new(ui->st.independent_edges ? "左侧边缘宽度" : "左右边缘宽度");
    gtk_widget_set_halign(lr_t, GTK_ALIGN_START);
    gtk_widget_set_hexpand(lr_t, TRUE);
    GtkWidget *lr_v = gtk_label_new("");
    gtk_widget_add_css_class(lr_v, "numeric");
    c->lr_val_label = GTK_LABEL(lr_v);
    gtk_box_append(GTK_BOX(lr_hdr), lr_t);
    gtk_box_append(GTK_BOX(lr_hdr), lr_v);
    gtk_box_append(GTK_BOX(inner), lr_hdr);

    GtkWidget *lr_s = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, 0.0, 25.0, 1.0);
    gtk_scale_set_draw_value(GTK_SCALE(lr_s), FALSE);
    c->lr_scale = GTK_SCALE(lr_s);
    g_signal_connect(lr_s, "value-changed", G_CALLBACK(calib_on_lr_changed), c);
    gtk_box_append(GTK_BOX(inner), lr_s);

    /* Top/Bottom slider */
    GtkWidget *tb_hdr = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    GtkWidget *tb_t = gtk_label_new(ui->st.independent_edges ? "顶部边缘宽度" : "上下边缘宽度");
    gtk_widget_set_halign(tb_t, GTK_ALIGN_START);
    gtk_widget_set_hexpand(tb_t, TRUE);
    GtkWidget *tb_v = gtk_label_new("");
    gtk_widget_add_css_class(tb_v, "numeric");
    c->tb_val_label = GTK_LABEL(tb_v);
    gtk_box_append(GTK_BOX(tb_hdr), tb_t);
    gtk_box_append(GTK_BOX(tb_hdr), tb_v);
    gtk_box_append(GTK_BOX(inner), tb_hdr);

    GtkWidget *tb_s = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, 0.0, 20.0, 1.0);
    gtk_scale_set_draw_value(GTK_SCALE(tb_s), FALSE);
    c->tb_scale = GTK_SCALE(tb_s);
    g_signal_connect(tb_s, "value-changed", G_CALLBACK(calib_on_tb_changed), c);
    gtk_box_append(GTK_BOX(inner), tb_s);

    /* Done button */
    GtkWidget *done_btn = gtk_button_new_with_label("完成并关闭");
    gtk_widget_add_css_class(done_btn, "suggested-action");
    gtk_widget_add_css_class(done_btn, "pill");
    gtk_widget_set_halign(done_btn, GTK_ALIGN_CENTER);
    gtk_widget_set_margin_top(done_btn, 6);
    g_signal_connect(done_btn, "clicked", G_CALLBACK(calib_on_done_clicked), c);
    gtk_box_append(GTK_BOX(inner), done_btn);

    gtk_box_append(GTK_BOX(card), inner);
    gtk_overlay_add_overlay(GTK_OVERLAY(overlay), card);
    gtk_window_set_child(GTK_WINDOW(win), overlay);

    g_signal_connect(win, "close-request", G_CALLBACK(calib_on_close_req), c);

    calib_sync_controls(c);

    /* Connect live touch monitor stream */
    c->cancel = g_cancellable_new();
    g_autoptr(GSocketClient) client = g_socket_client_new();
    g_autoptr(GSocketAddress) addr = g_unix_socket_address_new(EDGE_SOCK_PATH);
    g_socket_client_connect_async(client, G_SOCKET_CONNECTABLE(addr), c->cancel,
                                  calib_on_connected, c);

    c->anim_timer_id = g_timeout_add(33, calib_anim_tick, c);

    gtk_window_fullscreen(GTK_WINDOW(win));
    gtk_window_present(GTK_WINDOW(win));
}

/* ---------- Daemon Sync ---------- */

static void on_state_reply(JsonObject *root, const char *err, gpointer user_data) {
    EdgeSettingsUI *ui = (EdgeSettingsUI *)user_data;
    if (!ui || !ui->alive)
        return;

    if (!root || err) {
        ui->st.connected = false;
        g_autofree char *desc = g_strdup_printf("边缘防误触服务未就绪：%s", err ? err : "未知错误");
        adw_preferences_group_set_description(ui->main_group, desc);
        return;
    }

    parse_state_into(&ui->st, root);
    apply_state_to_ui(ui);
    if (ui->calib)
        calib_sync_controls(ui->calib);
}

static void refresh_state(EdgeSettingsUI *ui) {
    if (!ui || !ui->alive)
        return;
    send_json_request("{\"cmd\":\"get_state\"}\n", on_state_reply, ui);
}

static void push_config_now(EdgeSettingsUI *ui) {
    if (!ui || !ui->alive)
        return;
    if (ui->save_debounce_id) {
        g_source_remove(ui->save_debounce_id);
        ui->save_debounce_id = 0;
    }
    const EdgeState *st = &ui->st;
    g_autofree char *payload = g_strdup_printf(
        "{\"cmd\":\"set_config\",\"enabled\":%s,\"mode\":\"%s\","
        "\"follow_rotation\":%s,\"independent_edges\":%s,"
        "\"left_mm\":%.1f,\"right_mm\":%.1f,\"top_mm\":%.1f,\"bottom_mm\":%.1f}\n",
        st->enabled ? "true" : "false",
        MODE_KEYS[st->mode_idx >= 0 && st->mode_idx < 3 ? st->mode_idx : 0],
        st->follow_rotation ? "true" : "false",
        st->independent_edges ? "true" : "false",
        st->left_mm,
        st->independent_edges ? st->right_mm : st->left_mm,
        st->top_mm,
        st->independent_edges ? st->bottom_mm : st->top_mm);
    send_json_request(payload, on_state_reply, ui);
}

static gboolean on_save_debounce(gpointer user_data) {
    EdgeSettingsUI *ui = (EdgeSettingsUI *)user_data;
    ui->save_debounce_id = 0;
    push_config_now(ui);
    return G_SOURCE_REMOVE;
}

static void schedule_push_config(EdgeSettingsUI *ui) {
    if (!ui || !ui->alive)
        return;
    if (ui->save_debounce_id)
        g_source_remove(ui->save_debounce_id);
    ui->save_debounce_id = g_timeout_add(60, on_save_debounce, ui);
}

/* ---------- UI Synchronization ---------- */

static void apply_state_to_ui(EdgeSettingsUI *ui) {
    if (!ui || !ui->alive)
        return;
    ui->syncing_ui = true;
    const EdgeState *st = &ui->st;

    if (!st->connected) {
        adw_preferences_group_set_description(ui->main_group, "正在连接边缘防误触服务…");
    } else if (!st->enabled) {
        adw_preferences_group_set_description(
            ui->main_group, "已关闭 · 触摸屏边缘区域正常响应触控");
    } else {
        bool portrait = st->follow_rotation && ((st->transform & 1) == 1);
        g_autofree char *desc = g_strdup_printf(
            "已启用 · %s · 当前：%s · 已拦截 %llu 次误触（手写笔不受影响）",
            mode_short_label(st->mode_idx),
            portrait ? "竖屏" : "横屏",
            (unsigned long long)st->blocked_count);
        adw_preferences_group_set_description(ui->main_group, desc);
    }

    adw_switch_row_set_active(ui->enabled_row, st->enabled);
    adw_combo_row_set_selected(ui->mode_row, (guint)st->mode_idx);
    adw_action_row_set_subtitle(ADW_ACTION_ROW(ui->mode_row), mode_subtitle(st->mode_idx));
    adw_switch_row_set_active(ui->rotate_row, st->follow_rotation);
    adw_switch_row_set_active(ui->indep_row, st->independent_edges);

    gtk_range_set_value(GTK_RANGE(ui->lr_scale), st->left_mm);
    format_mm_label(ui->lr_val, st->left_mm);

    gtk_range_set_value(GTK_RANGE(ui->tb_scale), st->top_mm);
    format_mm_label(ui->tb_val, st->top_mm);

    gtk_range_set_value(GTK_RANGE(ui->left_scale), st->left_mm);
    format_mm_label(ui->left_val, st->left_mm);

    gtk_range_set_value(GTK_RANGE(ui->right_scale), st->right_mm);
    format_mm_label(ui->right_val, st->right_mm);

    gtk_range_set_value(GTK_RANGE(ui->top_scale), st->top_mm);
    format_mm_label(ui->top_val, st->top_mm);

    gtk_range_set_value(GTK_RANGE(ui->bottom_scale), st->bottom_mm);
    format_mm_label(ui->bottom_val, st->bottom_mm);

    bool indep = st->independent_edges;
    gtk_widget_set_visible(ui->lr_row, !indep);
    gtk_widget_set_visible(ui->tb_row, !indep);
    gtk_widget_set_visible(ui->left_row, indep);
    gtk_widget_set_visible(ui->right_row, indep);
    gtk_widget_set_visible(ui->top_row, indep);
    gtk_widget_set_visible(ui->bottom_row, indep);

    bool sens = st->enabled;
    gtk_widget_set_sensitive(GTK_WIDGET(ui->mode_row), sens);
    gtk_widget_set_sensitive(GTK_WIDGET(ui->rotate_row), sens);
    gtk_widget_set_sensitive(GTK_WIDGET(ui->indep_row), sens);
    gtk_widget_set_sensitive(ui->preset_row, sens);
    gtk_widget_set_sensitive(ui->lr_row, sens);
    gtk_widget_set_sensitive(ui->tb_row, sens);
    gtk_widget_set_sensitive(ui->left_row, sens);
    gtk_widget_set_sensitive(ui->right_row, sens);
    gtk_widget_set_sensitive(ui->top_row, sens);
    gtk_widget_set_sensitive(ui->bottom_row, sens);
    gtk_widget_set_sensitive(GTK_WIDGET(ui->calib_row), sens);

    if (ui->preview_area)
        gtk_widget_queue_draw(GTK_WIDGET(ui->preview_area));

    ui->syncing_ui = false;
}

/* ---------- Widget Callbacks ---------- */

static void on_switch_notify(GObject *obj, GParamSpec *pspec, gpointer user_data) {
    (void)pspec;
    EdgeSettingsUI *ui = (EdgeSettingsUI *)user_data;
    if (!ui || !ui->alive || ui->syncing_ui)
        return;

    if (obj == G_OBJECT(ui->enabled_row)) {
        ui->st.enabled = adw_switch_row_get_active(ui->enabled_row);
    } else if (obj == G_OBJECT(ui->rotate_row)) {
        ui->st.follow_rotation = adw_switch_row_get_active(ui->rotate_row);
    } else if (obj == G_OBJECT(ui->indep_row)) {
        ui->st.independent_edges = adw_switch_row_get_active(ui->indep_row);
        if (!ui->st.independent_edges) {
            ui->st.right_mm = ui->st.left_mm;
            ui->st.bottom_mm = ui->st.top_mm;
        }
    }
    apply_state_to_ui(ui);
    push_config_now(ui);
}

static void on_mode_notify(GObject *obj, GParamSpec *pspec, gpointer user_data) {
    (void)obj;
    (void)pspec;
    EdgeSettingsUI *ui = (EdgeSettingsUI *)user_data;
    if (!ui || !ui->alive || ui->syncing_ui)
        return;
    ui->st.mode_idx = (int)adw_combo_row_get_selected(ui->mode_row);
    apply_state_to_ui(ui);
    push_config_now(ui);
}

static void on_slider_changed(GtkRange *range, gpointer user_data) {
    EdgeSettingsUI *ui = (EdgeSettingsUI *)user_data;
    if (!ui || !ui->alive || ui->syncing_ui)
        return;

    double v = round(gtk_range_get_value(range));
    if (GTK_SCALE(range) == ui->lr_scale) {
        ui->st.left_mm = v;
        ui->st.right_mm = v;
        format_mm_label(ui->lr_val, v);
    } else if (GTK_SCALE(range) == ui->tb_scale) {
        ui->st.top_mm = v;
        ui->st.bottom_mm = v;
        format_mm_label(ui->tb_val, v);
    } else if (GTK_SCALE(range) == ui->left_scale) {
        ui->st.left_mm = v;
        format_mm_label(ui->left_val, v);
    } else if (GTK_SCALE(range) == ui->right_scale) {
        ui->st.right_mm = v;
        format_mm_label(ui->right_val, v);
    } else if (GTK_SCALE(range) == ui->top_scale) {
        ui->st.top_mm = v;
        format_mm_label(ui->top_val, v);
    } else if (GTK_SCALE(range) == ui->bottom_scale) {
        ui->st.bottom_mm = v;
        format_mm_label(ui->bottom_val, v);
    }

    if (ui->preview_area)
        gtk_widget_queue_draw(GTK_WIDGET(ui->preview_area));
    schedule_push_config(ui);
}

typedef struct {
    EdgeSettingsUI *ui;
    double lr_mm;
    double tb_mm;
} PresetData;

static void free_preset_data(gpointer data, GClosure *closure) {
    (void)closure;
    g_free(data);
}

static void on_preset_clicked(GtkButton *btn, gpointer user_data) {
    (void)btn;
    PresetData *pd = (PresetData *)user_data;
    if (!pd || !pd->ui || !pd->ui->alive)
        return;
    EdgeSettingsUI *ui = pd->ui;
    ui->st.left_mm = pd->lr_mm;
    ui->st.right_mm = pd->lr_mm;
    ui->st.top_mm = pd->tb_mm;
    ui->st.bottom_mm = pd->tb_mm;
    apply_state_to_ui(ui);
    push_config_now(ui);
}

static void on_calib_clicked(GtkWidget *w, gpointer user_data) {
    (void)w;
    open_calibration_overlay((EdgeSettingsUI *)user_data);
}

static gboolean on_poll_timer(gpointer user_data) {
    EdgeSettingsUI *ui = (EdgeSettingsUI *)user_data;
    if (!ui || !ui->alive)
        return G_SOURCE_REMOVE;
    /* Keep orientation & blocked counter fresh while Display panel is open */
    if (gtk_widget_get_mapped(ui->display_panel) && ui->save_debounce_id == 0)
        refresh_state(ui);
    return G_SOURCE_CONTINUE;
}

/* ---------- Slider Row Builder ---------- */

static GtkWidget *make_slider_row(const char *title, double min_v, double max_v,
                                  GtkScale **out_scale, GtkLabel **out_val,
                                  EdgeSettingsUI *ui) {
    GtkWidget *row = adw_preferences_row_new();
    gtk_list_box_row_set_activatable(GTK_LIST_BOX_ROW(row), FALSE);

    GtkWidget *vbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
    gtk_widget_set_margin_top(vbox, 10);
    gtk_widget_set_margin_bottom(vbox, 10);
    gtk_widget_set_margin_start(vbox, 12);
    gtk_widget_set_margin_end(vbox, 12);

    GtkWidget *hdr = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    GtkWidget *lbl = gtk_label_new(title);
    gtk_widget_set_halign(lbl, GTK_ALIGN_START);
    gtk_widget_set_hexpand(lbl, TRUE);

    GtkWidget *val = gtk_label_new("0 mm");
    gtk_widget_add_css_class(val, "dim-label");
    gtk_widget_add_css_class(val, "numeric");
    gtk_widget_set_halign(val, GTK_ALIGN_END);

    gtk_box_append(GTK_BOX(hdr), lbl);
    gtk_box_append(GTK_BOX(hdr), val);
    gtk_box_append(GTK_BOX(vbox), hdr);

    GtkWidget *scale = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, min_v, max_v, 1.0);
    gtk_scale_set_draw_value(GTK_SCALE(scale), FALSE);
    gtk_widget_set_hexpand(scale, TRUE);
    g_signal_connect(scale, "value-changed", G_CALLBACK(on_slider_changed), ui);
    gtk_box_append(GTK_BOX(vbox), scale);

    gtk_list_box_row_set_child(GTK_LIST_BOX_ROW(row), vbox);
    *out_scale = GTK_SCALE(scale);
    *out_val = GTK_LABEL(val);
    return row;
}

/* ---------- Injection into CcDisplayPanel ---------- */

static void edge_ui_destroy(gpointer data) {
    EdgeSettingsUI *ui = (EdgeSettingsUI *)data;
    if (!ui)
        return;
    ui->alive = false;
    if (ui->save_debounce_id) {
        g_source_remove(ui->save_debounce_id);
        ui->save_debounce_id = 0;
    }
    if (ui->poll_timer_id) {
        g_source_remove(ui->poll_timer_id);
        ui->poll_timer_id = 0;
    }
    if (ui->calib)
        close_calibration_overlay(ui->calib);
    g_free(ui);
}

static AdwPreferencesPage *find_main_preferences_page(GtkWidget *root, bool skip_nav_pages) {
    if (!root)
        return NULL;
    if (ADW_IS_PREFERENCES_PAGE(root))
        return ADW_PREFERENCES_PAGE(root);
    for (GtkWidget *c = gtk_widget_get_first_child(root); c; c = gtk_widget_get_next_sibling(c)) {
        if (skip_nav_pages && ADW_IS_NAVIGATION_PAGE(c))
            continue;
        AdwPreferencesPage *found = find_main_preferences_page(c, skip_nav_pages);
        if (found)
            return found;
    }
    return NULL;
}

static void inject_into_display_panel(GtkWidget *panel) {
    if (g_object_get_data(G_OBJECT(panel), EDGE_INJECT_KEY))
        return;

    AdwPreferencesPage *pref_page = find_main_preferences_page(panel, true);
    if (!pref_page)
        pref_page = find_main_preferences_page(panel, false);
    if (!pref_page)
        return;

    EdgeSettingsUI *ui = g_new0(EdgeSettingsUI, 1);
    ui->display_panel = panel;
    ui->pref_page = pref_page;
    ui->alive = true;
    ui->syncing_ui = true;
    ui->st.enabled = true;
    ui->st.follow_rotation = true;
    ui->st.left_mm = 5.0;
    ui->st.right_mm = 5.0;
    ui->st.phys_w_mm = PHYS_W_MM;
    ui->st.phys_h_mm = PHYS_H_MM;

    AdwPreferencesGroup *grp = ADW_PREFERENCES_GROUP(adw_preferences_group_new());
    adw_preferences_group_set_title(grp, "边缘防误触");
    adw_preferences_group_set_description(grp, "正在连接边缘防误触服务…");
    ui->main_group = grp;

    /* 1. Master toggle */
    GtkWidget *enabled_row = adw_switch_row_new();
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(enabled_row), "启用边缘防误触");
    adw_action_row_set_subtitle(ADW_ACTION_ROW(enabled_row),
                                "双手握持平板时拦截屏幕边缘误触，手写笔不受影响");
    adw_switch_row_set_active(ADW_SWITCH_ROW(enabled_row), TRUE);
    ui->enabled_row = ADW_SWITCH_ROW(enabled_row);
    g_signal_connect(enabled_row, "notify::active", G_CALLBACK(on_switch_notify), ui);
    adw_preferences_group_add(grp, enabled_row);

    /* 2. Miniature visual preview row */
    GtkWidget *prev_row = adw_preferences_row_new();
    gtk_list_box_row_set_activatable(GTK_LIST_BOX_ROW(prev_row), FALSE);
    GtkWidget *area = gtk_drawing_area_new();
    gtk_widget_set_size_request(area, 280, 155);
    gtk_widget_set_hexpand(area, TRUE);
    gtk_drawing_area_set_draw_func(GTK_DRAWING_AREA(area), draw_tablet_preview, ui, NULL);
    ui->preview_area = GTK_DRAWING_AREA(area);
    gtk_list_box_row_set_child(GTK_LIST_BOX_ROW(prev_row), area);
    adw_preferences_group_add(grp, prev_row);

    /* 3. Mode combo row */
    GtkWidget *mode_row = adw_combo_row_new();
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(mode_row), "防误触模式");
    adw_action_row_set_subtitle(ADW_ACTION_ROW(mode_row), mode_subtitle(0));
    const char *const mode_opts[] = {"标准屏蔽（推荐）", "严格屏蔽", "智能放行", NULL};
    g_autoptr(GtkStringList) mode_model = gtk_string_list_new(mode_opts);
    adw_combo_row_set_model(ADW_COMBO_ROW(mode_row), G_LIST_MODEL(mode_model));
    adw_combo_row_set_selected(ADW_COMBO_ROW(mode_row), 0);
    ui->mode_row = ADW_COMBO_ROW(mode_row);
    g_signal_connect(mode_row, "notify::selected", G_CALLBACK(on_mode_notify), ui);
    adw_preferences_group_add(grp, mode_row);

    /* 4. Quick presets row */
    GtkWidget *preset_row = adw_action_row_new();
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(preset_row), "快速预设");
    adw_action_row_set_subtitle(ADW_ACTION_ROW(preset_row), "一键应用常用双手握持误触宽度");
    GtkWidget *pbox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_widget_set_valign(pbox, GTK_ALIGN_CENTER);
    struct {
        const char *label;
        double lr;
        double tb;
    } presets[] = {
        {"窄 4mm", 4.0, 0.0},
        {"适中 6mm", 6.0, 0.0},
        {"宽 10mm", 10.0, 0.0},
        {"重度 14mm", 14.0, 4.0},
    };
    for (size_t i = 0; i < G_N_ELEMENTS(presets); i++) {
        GtkWidget *btn = gtk_button_new_with_label(presets[i].label);
        gtk_widget_add_css_class(btn, "pill");
        PresetData *pd = g_new0(PresetData, 1);
        pd->ui = ui;
        pd->lr_mm = presets[i].lr;
        pd->tb_mm = presets[i].tb;
        g_signal_connect_data(btn, "clicked", G_CALLBACK(on_preset_clicked), pd,
                              free_preset_data, 0);
        gtk_box_append(GTK_BOX(pbox), btn);
    }
    adw_action_row_add_suffix(ADW_ACTION_ROW(preset_row), pbox);
    ui->preset_row = preset_row;
    adw_preferences_group_add(grp, preset_row);

    /* 5. Symmetric sliders */
    ui->lr_row = make_slider_row("左右边缘误触区宽度", 0.0, 25.0, &ui->lr_scale, &ui->lr_val, ui);
    adw_preferences_group_add(grp, ui->lr_row);

    ui->tb_row = make_slider_row("上下边缘误触区宽度", 0.0, 20.0, &ui->tb_scale, &ui->tb_val, ui);
    adw_preferences_group_add(grp, ui->tb_row);

    /* 6. Independent 4-edge sliders (hidden unless independent_edges is ON) */
    ui->left_row = make_slider_row("左侧边缘宽度", 0.0, 25.0, &ui->left_scale, &ui->left_val, ui);
    adw_preferences_group_add(grp, ui->left_row);

    ui->right_row = make_slider_row("右侧边缘宽度", 0.0, 25.0, &ui->right_scale, &ui->right_val, ui);
    adw_preferences_group_add(grp, ui->right_row);

    ui->top_row = make_slider_row("顶部边缘宽度", 0.0, 20.0, &ui->top_scale, &ui->top_val, ui);
    adw_preferences_group_add(grp, ui->top_row);

    ui->bottom_row = make_slider_row("底部边缘宽度", 0.0, 20.0, &ui->bottom_scale, &ui->bottom_val, ui);
    adw_preferences_group_add(grp, ui->bottom_row);

    /* 7. Independent edges switch */
    GtkWidget *indep_row = adw_switch_row_new();
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(indep_row), "分别调节四条边");
    adw_action_row_set_subtitle(ADW_ACTION_ROW(indep_row),
                                "开启后可单独设置左、右、上、下误触宽度（例如避让左侧 Dock）");
    ui->indep_row = ADW_SWITCH_ROW(indep_row);
    g_signal_connect(indep_row, "notify::active", G_CALLBACK(on_switch_notify), ui);
    adw_preferences_group_add(grp, indep_row);

    /* 8. Follow rotation switch */
    GtkWidget *rot_row = adw_switch_row_new();
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(rot_row), "跟随屏幕旋转");
    adw_action_row_set_subtitle(ADW_ACTION_ROW(rot_row),
                                "横竖屏切换时自动旋转误触区，始终保护左右握持边");
    adw_switch_row_set_active(ADW_SWITCH_ROW(rot_row), TRUE);
    ui->rotate_row = ADW_SWITCH_ROW(rot_row);
    g_signal_connect(rot_row, "notify::active", G_CALLBACK(on_switch_notify), ui);
    adw_preferences_group_add(grp, rot_row);

    /* 9. Fullscreen calibration & live touch tester */
    GtkWidget *calib_row = adw_action_row_new();
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(calib_row), "全屏实时预览与校准");
    adw_action_row_set_subtitle(ADW_ACTION_ROW(calib_row),
                                "按 1:1 真实尺寸显示边缘误触范围，握持屏幕实时查看拦截效果");
    gtk_list_box_row_set_activatable(GTK_LIST_BOX_ROW(calib_row), TRUE);
    GtkWidget *calib_btn = gtk_button_new_with_label("打开校准");
    gtk_widget_set_valign(calib_btn, GTK_ALIGN_CENTER);
    gtk_widget_add_css_class(calib_btn, "suggested-action");
    g_signal_connect(calib_btn, "clicked", G_CALLBACK(on_calib_clicked), ui);
    g_signal_connect(calib_row, "activated", G_CALLBACK(on_calib_clicked), ui);
    adw_action_row_add_suffix(ADW_ACTION_ROW(calib_row), calib_btn);
    ui->calib_row = ADW_ACTION_ROW(calib_row);
    adw_preferences_group_add(grp, calib_row);

    adw_preferences_page_add(pref_page, grp);

    g_object_set_data_full(G_OBJECT(panel), EDGE_INJECT_KEY, ui, edge_ui_destroy);
    ui->syncing_ui = false;
    apply_state_to_ui(ui);
    refresh_state(ui);

    ui->poll_timer_id = g_timeout_add_seconds(2, on_poll_timer, ui);
}

/* ---------- Widget Tree Watcher & LD_PRELOAD Hook ---------- */

static void walk_widget_tree(GtkWidget *w) {
    if (!w)
        return;
    const char *tname = G_OBJECT_TYPE_NAME(w);
    if (tname && g_strcmp0(tname, "CcDisplayPanel") == 0) {
        inject_into_display_panel(w);
        return;
    }
    for (GtkWidget *c = gtk_widget_get_first_child(w); c; c = gtk_widget_get_next_sibling(c)) {
        walk_widget_tree(c);
    }
}

static gboolean scan_windows_cb(gpointer user_data) {
    (void)user_data;
    GListModel *toplevels = gtk_window_get_toplevels();
    if (!toplevels)
        return G_SOURCE_CONTINUE;
    guint n = g_list_model_get_n_items(toplevels);
    for (guint i = 0; i < n; i++) {
        GtkWidget *win = g_list_model_get_item(toplevels, i);
        if (win) {
            walk_widget_tree(win);
            g_object_unref(win);
        }
    }
    return G_SOURCE_CONTINUE;
}

static bool is_gnome_control_center(void) {
    char comm[64] = {0};
    FILE *f = fopen("/proc/self/comm", "r");
    if (!f)
        return false;
    if (!fgets(comm, sizeof(comm), f)) {
        fclose(f);
        return false;
    }
    fclose(f);
    return g_str_has_prefix(comm, "gnome-control-c");
}

int g_application_run(GApplication *application, int argc, char **argv) {
    typedef int (*real_fn_t)(GApplication *, int, char **);
    static real_fn_t real_fn = NULL;
    if (!real_fn)
        real_fn = (real_fn_t)dlsym(RTLD_NEXT, "g_application_run");

    if (is_gnome_control_center()) {
        g_timeout_add(350, scan_windows_cb, NULL);
    }
    return real_fn(application, argc, argv);
}
