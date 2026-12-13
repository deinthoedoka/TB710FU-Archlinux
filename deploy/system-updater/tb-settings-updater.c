/*
 * TB710FU System Updater Settings integration for GNOME Control Center 51
 * (GTK4 + Libadwaita + json-glib).
 *
 * Loaded via LD_PRELOAD from /usr/local/bin/gnome-control-center wrapper
 * (chains cleanly alongside libtb-settings-face.so & libtb-settings-edge.so
 * via RTLD_NEXT on g_application_run).
 *
 * Watches for CcSystemPanel ("Settings -> System") and injects a native
 * "系统更新" entry row that pushes a full AdwNavigationPage onto the Settings
 * window's AdwNavigationView. Communicates asynchronously over
 * /run/tb-updater/control.sock with the socket-activated root daemon
 * tb-updaterd.
 */

#define _GNU_SOURCE
#include <adwaita.h>
#include <dlfcn.h>
#include <gio/gio.h>
#include <gio/gunixsocketaddress.h>
#include <gtk/gtk.h>
#include <json-glib/json-glib.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define UPDATER_INJECT_KEY "tb-system-updater-injected"
#define UPDATER_SOCK_PATH "/run/tb-updater/control.sock"

typedef struct _SystemPanelHook SystemPanelHook;
typedef struct _UpdatePageUI UpdatePageUI;

static const char *MIRROR_PRESETS[] = {
    "https://ghfast.top/",
    "https://gh-proxy.com/",
    "",
    "__custom__",
};

static const int INTERVAL_HOURS[] = {6, 12, 24, 168};

struct _SystemPanelHook {
    GtkWidget *panel;
    AdwPreferencesGroup *entry_group;
    AdwActionRow *entry_row;
    GtkLabel *badge_label;
    bool alive;
    guint poll_id;
    UpdatePageUI *page;
};

struct _UpdatePageUI {
    SystemPanelHook *hook;
    AdwNavigationPage *nav_page;
    AdwDialog *fallback_dialog;
    bool alive;
    bool syncing_ui;

    /* Status hero widgets */
    GtkImage *status_icon;
    GtkLabel *status_title;
    GtkLabel *status_subtitle;
    GtkButton *check_btn;
    GtkButton *install_btn;
    GtkButton *reboot_btn;
    GtkWidget *progress_box;
    GtkProgressBar *progress_bar;
    GtkLabel *progress_label;

    /* Updates list */
    AdwPreferencesGroup *updates_group;
    GPtrArray *update_rows;
    AdwExpanderRow *notes_expander;
    GtkLabel *notes_label;
    int pending_update_count;
    bool pending_has_reboot;

    /* Logs */
    AdwPreferencesGroup *log_group;
    AdwExpanderRow *log_expander;
    GtkTextView *log_view;
    GtkTextBuffer *log_buf;

    /* Installed TB packages */
    AdwPreferencesGroup *installed_group;
    AdwExpanderRow *installed_expander;
    GPtrArray *installed_rows;

    /* Settings */
    AdwSwitchRow *auto_check_row;
    AdwComboRow *interval_row;
    AdwComboRow *mirror_combo;
    AdwEntryRow *mirror_entry;
    GtkWidget *mirror_apply_btn;
    AdwActionRow *repo_info_row;
    AdwActionRow *sig_info_row;
    AdwActionRow *boot_backup_row;

    /* Live subscription socket */
    GCancellable *sub_cancel;
    GSocketConnection *sub_conn;
    GDataInputStream *sub_din;
    bool job_active;
};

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
            r->cb(NULL, err ? err->message : "连接断开", r->user_data);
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
            r->cb(NULL, err ? err->message : "无法连接到系统更新服务", r->user_data);
        oneshot_free(r);
        return;
    }

    GOutputStream *out = g_io_stream_get_output_stream(G_IO_STREAM(r->conn));
    if (!g_output_stream_write_all(out, r->payload, strlen(r->payload), NULL, NULL, &err)) {
        if (r->cb)
            r->cb(NULL, err ? err->message : "发送请求失败", r->user_data);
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
    g_autoptr(GSocketAddress) addr = g_unix_socket_address_new(UPDATER_SOCK_PATH);
    g_socket_client_connect_async(client, G_SOCKET_CONNECTABLE(addr), NULL, oneshot_on_connected, r);
}

static const char *json_str_or(JsonObject *obj, const char *key, const char *fallback) {
    if (!obj || !json_object_has_member(obj, key))
        return fallback;
    JsonNode *n = json_object_get_member(obj, key);
    if (!n || JSON_NODE_HOLDS_NULL(n))
        return fallback;
    const char *s = json_node_get_string(n);
    return s ? s : fallback;
}

static bool json_bool_or(JsonObject *obj, const char *key, bool fallback) {
    if (!obj || !json_object_has_member(obj, key))
        return fallback;
    JsonNode *n = json_object_get_member(obj, key);
    if (!n || JSON_NODE_HOLDS_NULL(n))
        return fallback;
    return json_node_get_boolean(n);
}

static int64_t json_int_or(JsonObject *obj, const char *key, int64_t fallback) {
    if (!obj || !json_object_has_member(obj, key))
        return fallback;
    JsonNode *n = json_object_get_member(obj, key);
    if (!n || JSON_NODE_HOLDS_NULL(n))
        return fallback;
    return json_node_get_int(n);
}

static double json_double_or(JsonObject *obj, const char *key, double fallback) {
    if (!obj || !json_object_has_member(obj, key))
        return fallback;
    JsonNode *n = json_object_get_member(obj, key);
    if (!n || JSON_NODE_HOLDS_NULL(n))
        return fallback;
    return json_node_get_double(n);
}

static void reload_user_timer_async(void) {
    const char *argv[] = {"systemctl", "--user", "daemon-reload", NULL};
    g_spawn_async(NULL, (char **)argv, NULL, G_SPAWN_SEARCH_PATH, NULL, NULL, NULL, NULL);
}

/* ---------- Forward declarations ---------- */

static void apply_status_to_entry(SystemPanelHook *hook, JsonObject *root, const char *err);
static void apply_status_to_page(UpdatePageUI *ui, JsonObject *root);
static void open_updater_page(SystemPanelHook *hook);

/* ---------- Log buffer helpers ---------- */

static void log_append_line(UpdatePageUI *ui, const char *line) {
    if (!ui || !ui->alive || !ui->log_buf || !line)
        return;
    GtkTextIter end;
    gtk_text_buffer_get_end_iter(ui->log_buf, &end);
    gtk_text_buffer_insert(ui->log_buf, &end, line, -1);
    gtk_text_buffer_insert(ui->log_buf, &end, "\n", 1);

    GtkTextMark *mark = gtk_text_buffer_get_insert(ui->log_buf);
    gtk_text_buffer_get_end_iter(ui->log_buf, &end);
    gtk_text_buffer_place_cursor(ui->log_buf, &end);
    if (ui->log_view)
        gtk_text_view_scroll_to_mark(ui->log_view, mark, 0.0, FALSE, 0.0, 1.0);
}

static void log_set_from_array(UpdatePageUI *ui, JsonArray *arr) {
    if (!ui || !ui->alive || !ui->log_buf)
        return;
    gtk_text_buffer_set_text(ui->log_buf, "", 0);
    if (!arr)
        return;
    guint n = json_array_get_length(arr);
    for (guint i = 0; i < n; i++) {
        const char *s = json_array_get_string_element(arr, i);
        if (s)
            log_append_line(ui, s);
    }
    gtk_widget_set_visible(GTK_WIDGET(ui->log_group), n > 0);
}

/* ---------- Live event subscription stream ---------- */

static void stop_subscription(UpdatePageUI *ui) {
    if (!ui)
        return;
    if (ui->sub_cancel) {
        g_cancellable_cancel(ui->sub_cancel);
        g_clear_object(&ui->sub_cancel);
    }
    g_clear_object(&ui->sub_din);
    if (ui->sub_conn) {
        g_io_stream_close(G_IO_STREAM(ui->sub_conn), NULL, NULL);
        g_clear_object(&ui->sub_conn);
    }
}

static void sub_read_next(UpdatePageUI *ui);

static void sub_on_line(GObject *src, GAsyncResult *res, gpointer user_data) {
    UpdatePageUI *ui = (UpdatePageUI *)user_data;
    g_autoptr(GError) err = NULL;
    gsize len = 0;
    g_autofree char *line = g_data_input_stream_read_line_finish_utf8(
        G_DATA_INPUT_STREAM(src), res, &len, &err);

    if (!ui->alive)
        return;
    if (!line) {
        stop_subscription(ui);
        return;
    }

    g_autoptr(JsonParser) parser = json_parser_new();
    if (json_parser_load_from_data(parser, line, (gssize)len, NULL)) {
        JsonNode *node = json_parser_get_root(parser);
        if (node && JSON_NODE_HOLDS_OBJECT(node)) {
            JsonObject *obj = json_node_get_object(node);
            const char *ev = json_str_or(obj, "event", "");
            if (g_strcmp0(ev, "snapshot") == 0 || g_strcmp0(ev, "done") == 0) {
                if (json_object_has_member(obj, "status")) {
                    JsonObject *st = json_object_get_object_member(obj, "status");
                    apply_status_to_page(ui, st);
                    if (ui->hook && ui->hook->alive)
                        apply_status_to_entry(ui->hook, st, NULL);
                }
            } else if (g_strcmp0(ev, "progress") == 0) {
                double prog = json_double_or(obj, "progress", 0.0);
                const char *msg = json_str_or(obj, "message", "");
                ui->job_active = true;
                gtk_widget_set_visible(ui->progress_box, TRUE);
                gtk_progress_bar_set_fraction(ui->progress_bar, prog);
                gtk_label_set_text(ui->progress_label, msg);
                gtk_widget_set_sensitive(GTK_WIDGET(ui->check_btn), FALSE);
                gtk_widget_set_sensitive(GTK_WIDGET(ui->install_btn), FALSE);
            } else if (g_strcmp0(ev, "log") == 0) {
                const char *l = json_str_or(obj, "line", "");
                gtk_widget_set_visible(GTK_WIDGET(ui->log_group), TRUE);
                log_append_line(ui, l);
            }
        }
    }

    sub_read_next(ui);
}

static void sub_read_next(UpdatePageUI *ui) {
    if (!ui || !ui->alive || !ui->sub_din || !ui->sub_cancel)
        return;
    g_data_input_stream_read_line_async(
        ui->sub_din, G_PRIORITY_DEFAULT, ui->sub_cancel, sub_on_line, ui);
}

static void sub_on_connected(GObject *src, GAsyncResult *res, gpointer user_data) {
    UpdatePageUI *ui = (UpdatePageUI *)user_data;
    g_autoptr(GError) err = NULL;
    GSocketConnection *conn = g_socket_client_connect_finish(G_SOCKET_CLIENT(src), res, &err);
    if (!conn) {
        if (ui->alive) {
            gtk_label_set_text(ui->status_title, "无法连接到更新服务");
            gtk_label_set_text(ui->status_subtitle,
                               err ? err->message : "请确认 tb-updaterd.socket 已启用");
        }
        return;
    }
    if (!ui->alive) {
        g_io_stream_close(G_IO_STREAM(conn), NULL, NULL);
        g_object_unref(conn);
        return;
    }

    ui->sub_conn = conn;
    GOutputStream *out = g_io_stream_get_output_stream(G_IO_STREAM(conn));
    const char *msg = "{\"cmd\":\"subscribe\"}\n";
    if (!g_output_stream_write_all(out, msg, strlen(msg), NULL, ui->sub_cancel, &err)) {
        stop_subscription(ui);
        return;
    }

    ui->sub_din = g_data_input_stream_new(g_io_stream_get_input_stream(G_IO_STREAM(conn)));
    sub_read_next(ui);
}

static void start_subscription(UpdatePageUI *ui) {
    stop_subscription(ui);
    if (!ui || !ui->alive)
        return;
    ui->sub_cancel = g_cancellable_new();
    g_autoptr(GSocketClient) client = g_socket_client_new();
    g_autoptr(GSocketAddress) addr = g_unix_socket_address_new(UPDATER_SOCK_PATH);
    g_socket_client_connect_async(
        client, G_SOCKET_CONNECTABLE(addr), ui->sub_cancel, sub_on_connected, ui);
}

/* ---------- Action callbacks ---------- */

static void on_simple_cmd_reply(JsonObject *root, const char *err, gpointer user_data) {
    UpdatePageUI *ui = (UpdatePageUI *)user_data;
    if (!ui || !ui->alive)
        return;
    if (err || (root && !json_bool_or(root, "ok", true))) {
        const char *msg = err ? err : json_str_or(root, "error", "操作失败");
        gtk_widget_set_visible(ui->progress_box, TRUE);
        gtk_label_set_text(ui->progress_label, msg);
    }
}

static void on_check_clicked(GtkButton *btn, gpointer user_data) {
    (void)btn;
    UpdatePageUI *ui = (UpdatePageUI *)user_data;
    if (!ui || !ui->alive || ui->job_active)
        return;
    if (!ui->sub_conn)
        start_subscription(ui);
    gtk_text_buffer_set_text(ui->log_buf, "", 0);
    gtk_widget_set_visible(ui->progress_box, TRUE);
    gtk_progress_bar_set_fraction(ui->progress_bar, 0.08);
    gtk_label_set_text(ui->progress_label, "正在检查更新…");
    gtk_widget_set_sensitive(GTK_WIDGET(ui->check_btn), FALSE);
    gtk_widget_set_sensitive(GTK_WIDGET(ui->install_btn), FALSE);
    send_json_request("{\"cmd\":\"check\"}\n", on_simple_cmd_reply, ui);
}

static void on_install_confirm_response(GObject *src, GAsyncResult *res, gpointer user_data) {
    UpdatePageUI *ui = (UpdatePageUI *)user_data;
    const char *resp = adw_alert_dialog_choose_finish(ADW_ALERT_DIALOG(src), res);
    if (!ui || !ui->alive)
        return;
    if (g_strcmp0(resp, "install") != 0)
        return;
    if (!ui->sub_conn)
        start_subscription(ui);
    gtk_text_buffer_set_text(ui->log_buf, "", 0);
    gtk_widget_set_visible(GTK_WIDGET(ui->log_group), TRUE);
    adw_expander_row_set_expanded(ui->log_expander, TRUE);
    gtk_widget_set_visible(ui->progress_box, TRUE);
    gtk_progress_bar_set_fraction(ui->progress_bar, 0.08);
    gtk_label_set_text(ui->progress_label, "正在准备安装…");
    gtk_widget_set_sensitive(GTK_WIDGET(ui->check_btn), FALSE);
    gtk_widget_set_sensitive(GTK_WIDGET(ui->install_btn), FALSE);
    send_json_request("{\"cmd\":\"install\"}\n", on_simple_cmd_reply, ui);
}

static void on_install_clicked(GtkButton *btn, gpointer user_data) {
    (void)btn;
    UpdatePageUI *ui = (UpdatePageUI *)user_data;
    if (!ui || !ui->alive || ui->job_active || ui->pending_update_count <= 0)
        return;

    const char *body = ui->pending_has_reboot
        ? "本次更新包含内核或引导镜像（boot.img）。安装前将自动备份当前启动槽并在写入后复验 SHA256，安装完成后需要重启平板。\n\n更新过程仅同步 [tb710fu] 专属源，不会改动 Arch 上游系统包。"
        : "将从 [tb710fu] 专属源下载并安装全部可用设备更新，不会触碰 Arch 上游系统包。确认继续吗？";

    AdwDialog *dlg = adw_alert_dialog_new("确认安装系统更新？", body);
    adw_alert_dialog_add_responses(ADW_ALERT_DIALOG(dlg),
                                   "cancel", "取消",
                                   "install", "立即安装",
                                   NULL);
    adw_alert_dialog_set_response_appearance(
        ADW_ALERT_DIALOG(dlg), "install", ADW_RESPONSE_SUGGESTED);
    adw_alert_dialog_set_default_response(ADW_ALERT_DIALOG(dlg), "install");
    adw_alert_dialog_set_close_response(ADW_ALERT_DIALOG(dlg), "cancel");
    adw_alert_dialog_choose(ADW_ALERT_DIALOG(dlg), GTK_WIDGET(ui->nav_page),
                            NULL, on_install_confirm_response, ui);
}

static void on_reboot_confirm_response(GObject *src, GAsyncResult *res, gpointer user_data) {
    UpdatePageUI *ui = (UpdatePageUI *)user_data;
    const char *resp = adw_alert_dialog_choose_finish(ADW_ALERT_DIALOG(src), res);
    if (!ui || !ui->alive)
        return;
    if (g_strcmp0(resp, "reboot") == 0) {
        send_json_request("{\"cmd\":\"reboot\"}\n", NULL, NULL);
    }
}

static void on_reboot_clicked(GtkButton *btn, gpointer user_data) {
    (void)btn;
    UpdatePageUI *ui = (UpdatePageUI *)user_data;
    if (!ui || !ui->alive)
        return;
    AdwDialog *dlg = adw_alert_dialog_new(
        "立即重启平板？",
        "请确保已保存所有未保存的工作。重启后将启用新的内核/引导镜像。");
    adw_alert_dialog_add_responses(ADW_ALERT_DIALOG(dlg),
                                   "cancel", "稍后重启",
                                   "reboot", "立即重启",
                                   NULL);
    adw_alert_dialog_set_response_appearance(
        ADW_ALERT_DIALOG(dlg), "reboot", ADW_RESPONSE_DESTRUCTIVE);
    adw_alert_dialog_set_close_response(ADW_ALERT_DIALOG(dlg), "cancel");
    adw_alert_dialog_choose(ADW_ALERT_DIALOG(dlg), GTK_WIDGET(ui->nav_page),
                            NULL, on_reboot_confirm_response, ui);
}

static void on_rollback_confirm_response(GObject *src, GAsyncResult *res, gpointer user_data) {
    UpdatePageUI *ui = (UpdatePageUI *)user_data;
    const char *resp = adw_alert_dialog_choose_finish(ADW_ALERT_DIALOG(src), res);
    if (!ui || !ui->alive)
        return;
    if (g_strcmp0(resp, "rollback") != 0)
        return;
    if (!ui->sub_conn)
        start_subscription(ui);
    gtk_text_buffer_set_text(ui->log_buf, "", 0);
    gtk_widget_set_visible(GTK_WIDGET(ui->log_group), TRUE);
    adw_expander_row_set_expanded(ui->log_expander, TRUE);
    send_json_request("{\"cmd\":\"rollback_boot\"}\n", on_simple_cmd_reply, ui);
}

static void on_rollback_clicked(GtkButton *btn, gpointer user_data) {
    (void)btn;
    UpdatePageUI *ui = (UpdatePageUI *)user_data;
    if (!ui || !ui->alive || ui->job_active)
        return;
    AdwDialog *dlg = adw_alert_dialog_new(
        "回滚上一次引导镜像？",
        "将把最近一次更新前自动备份的 boot.img 写回当前启动槽并复验 SHA256，完成后需重启生效。");
    adw_alert_dialog_add_responses(ADW_ALERT_DIALOG(dlg),
                                   "cancel", "取消",
                                   "rollback", "确认回滚",
                                   NULL);
    adw_alert_dialog_set_response_appearance(
        ADW_ALERT_DIALOG(dlg), "rollback", ADW_RESPONSE_DESTRUCTIVE);
    adw_alert_dialog_set_close_response(ADW_ALERT_DIALOG(dlg), "cancel");
    adw_alert_dialog_choose(ADW_ALERT_DIALOG(dlg), GTK_WIDGET(ui->nav_page),
                            NULL, on_rollback_confirm_response, ui);
}

static void on_config_saved(JsonObject *root, const char *err, gpointer user_data) {
    UpdatePageUI *ui = (UpdatePageUI *)user_data;
    if (!ui || !ui->alive)
        return;
    if (err || !root || !json_bool_or(root, "ok", false)) {
        const char *msg = err ? err : json_str_or(root, "error", "保存设置失败");
        gtk_widget_set_visible(ui->progress_box, TRUE);
        gtk_label_set_text(ui->progress_label, msg);
        return;
    }
    apply_status_to_page(ui, root);
    reload_user_timer_async();
}

static void send_config_update(UpdatePageUI *ui, const char *mirror_prefix) {
    if (!ui || !ui->alive)
        return;
    g_autoptr(JsonBuilder) b = json_builder_new();
    json_builder_begin_object(b);
    json_builder_set_member_name(b, "cmd");
    json_builder_add_string_value(b, "set_config");
    json_builder_set_member_name(b, "auto_check_enabled");
    json_builder_add_boolean_value(b, adw_switch_row_get_active(ui->auto_check_row));

    guint iv = adw_combo_row_get_selected(ui->interval_row);
    if (iv >= G_N_ELEMENTS(INTERVAL_HOURS))
        iv = 0;
    json_builder_set_member_name(b, "check_interval_hours");
    json_builder_add_int_value(b, INTERVAL_HOURS[iv]);

    if (mirror_prefix != NULL) {
        json_builder_set_member_name(b, "mirror_prefix");
        json_builder_add_string_value(b, mirror_prefix);
    }
    json_builder_end_object(b);

    g_autoptr(JsonGenerator) gen = json_generator_new();
    g_autoptr(JsonNode) root = json_builder_get_root(b);
    json_generator_set_root(gen, root);
    g_autofree char *s = json_generator_to_data(gen, NULL);
    g_autofree char *line = g_strdup_printf("%s\n", s);
    send_json_request(line, on_config_saved, ui);
}

static void on_auto_check_changed(GObject *obj, GParamSpec *pspec, gpointer user_data) {
    (void)obj;
    (void)pspec;
    UpdatePageUI *ui = (UpdatePageUI *)user_data;
    if (!ui || !ui->alive || ui->syncing_ui)
        return;
    send_config_update(ui, NULL);
}

static void on_interval_changed(GObject *obj, GParamSpec *pspec, gpointer user_data) {
    (void)obj;
    (void)pspec;
    UpdatePageUI *ui = (UpdatePageUI *)user_data;
    if (!ui || !ui->alive || ui->syncing_ui)
        return;
    send_config_update(ui, NULL);
}

static void on_mirror_combo_changed(GObject *obj, GParamSpec *pspec, gpointer user_data) {
    (void)obj;
    (void)pspec;
    UpdatePageUI *ui = (UpdatePageUI *)user_data;
    if (!ui || !ui->alive || ui->syncing_ui)
        return;
    guint sel = adw_combo_row_get_selected(ui->mirror_combo);
    bool is_custom = (sel == 3);
    gtk_widget_set_visible(GTK_WIDGET(ui->mirror_entry), is_custom);
    if (!is_custom && sel < 3) {
        send_config_update(ui, MIRROR_PRESETS[sel]);
    }
}

static void on_mirror_apply_clicked(GtkWidget *w, gpointer user_data) {
    (void)w;
    UpdatePageUI *ui = (UpdatePageUI *)user_data;
    if (!ui || !ui->alive)
        return;
    const char *txt = gtk_editable_get_text(GTK_EDITABLE(ui->mirror_entry));
    send_config_update(ui, txt ? txt : "");
}

/* ---------- Apply status JSON to subpage UI ---------- */

static void clear_group_rows(AdwPreferencesGroup *grp, GPtrArray *arr) {
    if (!grp || !arr)
        return;
    for (guint i = 0; i < arr->len; i++) {
        GtkWidget *w = g_ptr_array_index(arr, i);
        if (w)
            adw_preferences_group_remove(grp, w);
    }
    g_ptr_array_set_size(arr, 0);
}

static void clear_expander_rows(AdwExpanderRow *exp, GPtrArray *arr) {
    if (!exp || !arr)
        return;
    for (guint i = 0; i < arr->len; i++) {
        GtkWidget *w = g_ptr_array_index(arr, i);
        if (w)
            adw_expander_row_remove(exp, w);
    }
    g_ptr_array_set_size(arr, 0);
}

static void apply_status_to_page(UpdatePageUI *ui, JsonObject *root) {
    if (!ui || !ui->alive || !root)
        return;

    ui->syncing_ui = true;

    const char *kernel = json_str_or(root, "kernel", "未知");
    const char *slot = json_str_or(root, "slot", "unknown");
    const char *eff_url = json_str_or(root, "effective_repo_url", "");
    bool reboot_req = json_bool_or(root, "reboot_required", false);

    JsonObject *cfg = json_object_has_member(root, "config")
        ? json_object_get_object_member(root, "config") : NULL;
    JsonObject *st = json_object_has_member(root, "state")
        ? json_object_get_object_member(root, "state") : NULL;
    JsonObject *job = json_object_has_member(root, "job")
        ? json_object_get_object_member(root, "job") : NULL;

    bool job_active = job ? json_bool_or(job, "active", false) : false;
    ui->job_active = job_active;

    const char *last_at = st ? json_str_or(st, "last_check_at", "") : "";
    const char *last_st = st ? json_str_or(st, "last_check_status", "never") : "never";
    const char *last_err = st ? json_str_or(st, "last_check_error", "") : "";

    /* Populate updates list */
    clear_group_rows(ui->updates_group, ui->update_rows);
    int upd_count = 0;
    int deferred_count = 0;
    bool has_reboot = false;
    const char *stage_title = "";
    const char *stage_hint = "";
    if (st && json_object_has_member(st, "stage_info")) {
        JsonNode *sn = json_object_get_member(st, "stage_info");
        if (sn && JSON_NODE_HOLDS_OBJECT(sn)) {
            JsonObject *si = json_node_get_object(sn);
            stage_title = json_str_or(si, "active_phase_title", "");
            stage_hint = json_str_or(si, "hint", "");
        }
    }
    if (stage_title[0] != '\0') {
        g_autofree char *gt = g_strdup_printf("可用更新 · %s", stage_title);
        adw_preferences_group_set_title(ui->updates_group, gt);
    } else {
        adw_preferences_group_set_title(ui->updates_group, "可用更新");
    }
    adw_preferences_group_set_description(ui->updates_group, stage_hint[0] ? stage_hint : NULL);

    if (st && json_object_has_member(st, "updates")) {
        JsonArray *arr = json_object_get_array_member(st, "updates");
        if (arr) {
            guint n = json_array_get_length(arr);
            for (guint i = 0; i < n; i++) {
                JsonObject *u = json_array_get_object_element(arr, i);
                if (!u)
                    continue;
                upd_count++;
                const char *name = json_str_or(u, "name", "");
                const char *action = json_str_or(u, "action", "upgrade");
                const char *cur_v = json_str_or(u, "current_version", "");
                const char *new_v = json_str_or(u, "new_version", "");
                const char *desc = json_str_or(u, "description", "");
                const char *dsize = json_str_or(u, "download_size", "");
                bool pkg_rb = json_bool_or(u, "reboot_required", false);
                bool pkg_barrier = json_bool_or(u, "reboot_barrier", false);
                if (pkg_rb)
                    has_reboot = true;

                GtkWidget *row = adw_action_row_new();
                adw_preferences_row_set_title(ADW_PREFERENCES_ROW(row), name);
                g_autofree char *ver_str = (g_strcmp0(action, "new") == 0)
                    ? g_strdup_printf("新增 %s%s%s%s%s",
                                      new_v,
                                      dsize[0] ? " · " : "", dsize,
                                      desc[0] ? " · " : "", desc)
                    : g_strdup_printf("%s → %s%s%s%s%s",
                                      cur_v, new_v,
                                      dsize[0] ? " · " : "", dsize,
                                      desc[0] ? " · " : "", desc);
                adw_action_row_set_subtitle(ADW_ACTION_ROW(row), ver_str);
                if (pkg_barrier || pkg_rb) {
                    GtkWidget *tag = gtk_label_new(pkg_barrier ? "需重启后继续" : "需重启");
                    gtk_widget_set_valign(tag, GTK_ALIGN_CENTER);
                    gtk_widget_add_css_class(tag, "warning");
                    gtk_widget_add_css_class(tag, "caption");
                    adw_action_row_add_suffix(ADW_ACTION_ROW(row), tag);
                }
                adw_preferences_group_add(ui->updates_group, row);
                g_ptr_array_add(ui->update_rows, row);
            }
        }
    }
    if (st && json_object_has_member(st, "deferred_updates")) {
        JsonArray *darr = json_object_get_array_member(st, "deferred_updates");
        if (darr) {
            deferred_count = (int)json_array_get_length(darr);
            if (deferred_count > 0) {
                GtkWidget *drow = adw_action_row_new();
                g_autofree char *dtitle = g_strdup_printf("还有 %d 个后续阶段更新待解锁", deferred_count);
                adw_preferences_row_set_title(ADW_PREFERENCES_ROW(drow), dtitle);
                adw_action_row_set_subtitle(
                    ADW_ACTION_ROW(drow),
                    stage_hint[0] ? stage_hint : "完成当前阶段更新后将自动分步解锁"
                );
                gtk_widget_set_sensitive(drow, FALSE);
                adw_preferences_group_add(ui->updates_group, drow);
                g_ptr_array_add(ui->update_rows, drow);
            }
        }
    }
    ui->pending_update_count = upd_count;
    ui->pending_has_reboot = has_reboot;

    /* Release notes if provided */
    const char *changelog = "";
    const char *rel_tag = "";
    if (st && json_object_has_member(st, "release_meta")) {
        JsonNode *rn = json_object_get_member(st, "release_meta");
        if (rn && JSON_NODE_HOLDS_OBJECT(rn)) {
            JsonObject *rm = json_node_get_object(rn);
            changelog = json_str_or(rm, "changelog", "");
            rel_tag = json_str_or(rm, "release_tag", "");
        }
    }
    if (changelog[0] != '\0') {
        g_autofree char *ntitle = rel_tag[0]
            ? g_strdup_printf("更新说明 (%s)", rel_tag)
            : g_strdup("更新说明");
        adw_preferences_row_set_title(ADW_PREFERENCES_ROW(ui->notes_expander), ntitle);
        gtk_label_set_text(ui->notes_label, changelog);
        gtk_widget_set_visible(GTK_WIDGET(ui->notes_expander), TRUE);
    } else {
        gtk_widget_set_visible(GTK_WIDGET(ui->notes_expander), FALSE);
    }
    gtk_widget_set_visible(GTK_WIDGET(ui->updates_group), upd_count > 0 || deferred_count > 0 || changelog[0] != '\0');

    /* Hero card status */
    if (job_active) {
        gtk_image_set_from_icon_name(ui->status_icon, "emblem-synchronizing-symbolic");
        gtk_label_set_text(ui->status_title,
                           g_strcmp0(json_str_or(job, "kind", ""), "install") == 0
                               ? "正在安装系统更新…"
                               : "正在检查系统更新…");
    } else if (reboot_req) {
        gtk_image_set_from_icon_name(ui->status_icon, "system-reboot-symbolic");
        gtk_label_set_text(ui->status_title, "需要重启以完成更新");
    } else if (upd_count > 0) {
        gtk_image_set_from_icon_name(ui->status_icon, "software-update-available-symbolic");
        g_autofree char *t = g_strdup_printf("发现 %d 个可用更新", upd_count);
        gtk_label_set_text(ui->status_title, t);
    } else if (g_strcmp0(last_st, "empty_repo") == 0) {
        gtk_image_set_from_icon_name(ui->status_icon, "emblem-ok-symbolic");
        gtk_label_set_text(ui->status_title, "更新源已就绪（暂无已发布补丁）");
    } else if (g_strcmp0(last_st, "error") == 0) {
        gtk_image_set_from_icon_name(ui->status_icon, "dialog-warning-symbolic");
        gtk_label_set_text(ui->status_title, "上次检查更新失败");
    } else if (g_strcmp0(last_st, "ok") == 0) {
        gtk_image_set_from_icon_name(ui->status_icon, "emblem-ok-symbolic");
        gtk_label_set_text(ui->status_title, "TB710FU 系统已是最新");
    } else {
        gtk_image_set_from_icon_name(ui->status_icon, "software-update-available-symbolic");
        gtk_label_set_text(ui->status_title, "尚未检查更新");
    }

    g_autofree char *sub = NULL;
    if (g_strcmp0(last_st, "error") == 0 && last_err[0]) {
        sub = g_strdup_printf("内核 %s (%s) · 错误: %s", kernel, slot, last_err);
    } else if (last_at[0]) {
        sub = g_strdup_printf("内核 %s · 活动槽位 %s · 上次检查 %s", kernel, slot, last_at);
    } else {
        sub = g_strdup_printf("内核 %s · 活动槽位 %s · 点击下方检查更新", kernel, slot);
    }
    gtk_label_set_text(ui->status_subtitle, sub);

    /* Buttons & progress */
    gtk_widget_set_sensitive(GTK_WIDGET(ui->check_btn), !job_active);
    gtk_widget_set_visible(GTK_WIDGET(ui->install_btn), upd_count > 0);
    gtk_widget_set_sensitive(GTK_WIDGET(ui->install_btn), !job_active && upd_count > 0);
    if (upd_count > 0) {
        g_autofree char *lbl = g_strdup_printf("下载并安装 (%d)", upd_count);
        gtk_button_set_label(ui->install_btn, lbl);
    }
    gtk_widget_set_visible(GTK_WIDGET(ui->reboot_btn), reboot_req && !job_active);

    if (job) {
        bool show_prog = job_active || (!json_bool_or(job, "ok", true));
        gtk_widget_set_visible(ui->progress_box, show_prog);
        gtk_progress_bar_set_fraction(ui->progress_bar, json_double_or(job, "progress", 0.0));
        gtk_label_set_text(ui->progress_label, json_str_or(job, "message", ""));
        if (json_object_has_member(job, "logs")) {
            JsonArray *logs = json_object_get_array_member(job, "logs");
            log_set_from_array(ui, logs);
        }
    }

    /* Installed TB packages */
    clear_expander_rows(ui->installed_expander, ui->installed_rows);
    int inst_n = 0;
    if (st && json_object_has_member(st, "installed_tb_packages")) {
        JsonArray *arr = json_object_get_array_member(st, "installed_tb_packages");
        if (arr) {
            guint n = json_array_get_length(arr);
            for (guint i = 0; i < n; i++) {
                JsonObject *p = json_array_get_object_element(arr, i);
                if (!p)
                    continue;
                inst_n++;
                GtkWidget *r = adw_action_row_new();
                adw_preferences_row_set_title(ADW_PREFERENCES_ROW(r), json_str_or(p, "name", ""));
                adw_action_row_set_subtitle(ADW_ACTION_ROW(r), json_str_or(p, "version", ""));
                adw_expander_row_add_row(ui->installed_expander, r);
                g_ptr_array_add(ui->installed_rows, r);
            }
        }
    }
    g_autofree char *inst_sub = inst_n > 0
        ? g_strdup_printf("已通过 [tb710fu] 源安装 %d 个设备包", inst_n)
        : g_strdup("尚未通过 [tb710fu] 源安装设备包");
    adw_expander_row_set_subtitle(ui->installed_expander, inst_sub);

    /* Settings controls */
    if (cfg) {
        adw_switch_row_set_active(ui->auto_check_row,
                                  json_bool_or(cfg, "auto_check_enabled", true));
        int64_t hrs = json_int_or(cfg, "check_interval_hours", 6);
        guint iv_idx = 0;
        for (guint i = 0; i < G_N_ELEMENTS(INTERVAL_HOURS); i++) {
            if (INTERVAL_HOURS[i] == hrs) {
                iv_idx = i;
                break;
            }
        }
        adw_combo_row_set_selected(ui->interval_row, iv_idx);

        const char *mp = json_str_or(cfg, "mirror_prefix", "");
        guint m_idx = 3; /* custom */
        if (g_strcmp0(mp, "https://ghfast.top/") == 0)
            m_idx = 0;
        else if (g_strcmp0(mp, "https://gh-proxy.com/") == 0)
            m_idx = 1;
        else if (mp[0] == '\0')
            m_idx = 2;
        adw_combo_row_set_selected(ui->mirror_combo, m_idx);
        gtk_widget_set_visible(GTK_WIDGET(ui->mirror_entry), m_idx == 3);
        gtk_editable_set_text(GTK_EDITABLE(ui->mirror_entry), mp);

        adw_action_row_set_subtitle(ui->repo_info_row, eff_url[0] ? eff_url : "deinthoedoka/tb710fu-update");
        const char *sig = json_str_or(cfg, "sig_level", "Optional TrustAll");
        g_autofree char *sig_desc = g_strcmp0(sig, "Required DatabaseOptional") == 0
            ? g_strdup("已启用 GPG 强签名校验 (Required)")
            : g_strdup_printf("%s（仅隔离同步 [tb710fu] 源，不触碰上游 Arch 源）", sig);
        adw_action_row_set_subtitle(ui->sig_info_row, sig_desc);
    }

    /* Boot backup row */
    JsonNode *bak_node = json_object_has_member(root, "boot_backup")
        ? json_object_get_member(root, "boot_backup") : NULL;
    if (bak_node && JSON_NODE_HOLDS_OBJECT(bak_node)) {
        JsonObject *bak = json_node_get_object(bak_node);
        g_autofree char *bsub = g_strdup_printf(
            "最近备份：%s (%s)",
            json_str_or(bak, "created_at", ""),
            json_str_or(bak, "slot", ""));
        adw_action_row_set_subtitle(ui->boot_backup_row, bsub);
        gtk_widget_set_visible(GTK_WIDGET(ui->boot_backup_row), TRUE);
    } else {
        gtk_widget_set_visible(GTK_WIDGET(ui->boot_backup_row), FALSE);
    }

    ui->syncing_ui = false;
}

/* ---------- Subpage construction & lifecycle ---------- */

static void on_page_destroy(GtkWidget *w, gpointer user_data) {
    (void)w;
    UpdatePageUI *ui = (UpdatePageUI *)user_data;
    if (!ui)
        return;
    ui->alive = false;
    stop_subscription(ui);
    if (ui->hook && ui->hook->page == ui)
        ui->hook->page = NULL;
    if (ui->update_rows)
        g_ptr_array_unref(ui->update_rows);
    if (ui->installed_rows)
        g_ptr_array_unref(ui->installed_rows);
    g_free(ui);
}

static GtkWidget *build_updater_page_content(UpdatePageUI *ui) {
    GtkWidget *toolbar = adw_toolbar_view_new();
    GtkWidget *hb = adw_header_bar_new();
    adw_toolbar_view_add_top_bar(ADW_TOOLBAR_VIEW(toolbar), hb);

    GtkWidget *pref_page = adw_preferences_page_new();
    adw_toolbar_view_set_content(ADW_TOOLBAR_VIEW(toolbar), pref_page);

    /* 1. Status Hero Group */
    AdwPreferencesGroup *hero_grp = ADW_PREFERENCES_GROUP(adw_preferences_group_new());
    GtkWidget *hero_row = adw_preferences_row_new();
    gtk_list_box_row_set_activatable(GTK_LIST_BOX_ROW(hero_row), FALSE);

    GtkWidget *vbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
    gtk_widget_set_margin_top(vbox, 18);
    gtk_widget_set_margin_bottom(vbox, 18);
    gtk_widget_set_margin_start(vbox, 16);
    gtk_widget_set_margin_end(vbox, 16);

    GtkWidget *hdr = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 14);
    gtk_widget_set_valign(hdr, GTK_ALIGN_CENTER);

    GtkWidget *icon = gtk_image_new_from_icon_name("software-update-available-symbolic");
    gtk_image_set_pixel_size(GTK_IMAGE(icon), 42);
    ui->status_icon = GTK_IMAGE(icon);
    gtk_box_append(GTK_BOX(hdr), icon);

    GtkWidget *tbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
    gtk_widget_set_hexpand(tbox, TRUE);
    GtkWidget *title = gtk_label_new("正在连接更新服务…");
    gtk_label_set_xalign(GTK_LABEL(title), 0.0f);
    gtk_label_set_wrap(GTK_LABEL(title), TRUE);
    gtk_widget_add_css_class(title, "title-3");
    ui->status_title = GTK_LABEL(title);

    GtkWidget *sub = gtk_label_new("请稍候");
    gtk_label_set_xalign(GTK_LABEL(sub), 0.0f);
    gtk_label_set_wrap(GTK_LABEL(sub), TRUE);
    gtk_widget_add_css_class(sub, "dim-label");
    gtk_widget_add_css_class(sub, "caption");
    ui->status_subtitle = GTK_LABEL(sub);

    gtk_box_append(GTK_BOX(tbox), title);
    gtk_box_append(GTK_BOX(tbox), sub);
    gtk_box_append(GTK_BOX(hdr), tbox);
    gtk_box_append(GTK_BOX(vbox), hdr);

    /* Action buttons */
    GtkWidget *btn_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    gtk_widget_set_margin_top(btn_box, 4);

    GtkWidget *check_btn = gtk_button_new_with_label("检查更新");
    gtk_widget_add_css_class(check_btn, "pill");
    g_signal_connect(check_btn, "clicked", G_CALLBACK(on_check_clicked), ui);
    ui->check_btn = GTK_BUTTON(check_btn);
    gtk_box_append(GTK_BOX(btn_box), check_btn);

    GtkWidget *install_btn = gtk_button_new_with_label("下载并安装");
    gtk_widget_add_css_class(install_btn, "pill");
    gtk_widget_add_css_class(install_btn, "suggested-action");
    gtk_widget_set_visible(install_btn, FALSE);
    g_signal_connect(install_btn, "clicked", G_CALLBACK(on_install_clicked), ui);
    ui->install_btn = GTK_BUTTON(install_btn);
    gtk_box_append(GTK_BOX(btn_box), install_btn);

    GtkWidget *reboot_btn = gtk_button_new_with_label("立即重启");
    gtk_widget_add_css_class(reboot_btn, "pill");
    gtk_widget_add_css_class(reboot_btn, "destructive-action");
    gtk_widget_set_visible(reboot_btn, FALSE);
    g_signal_connect(reboot_btn, "clicked", G_CALLBACK(on_reboot_clicked), ui);
    ui->reboot_btn = GTK_BUTTON(reboot_btn);
    gtk_box_append(GTK_BOX(btn_box), reboot_btn);

    gtk_box_append(GTK_BOX(vbox), btn_box);

    /* Progress bar */
    GtkWidget *pbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_widget_set_visible(pbox, FALSE);
    GtkWidget *pbar = gtk_progress_bar_new();
    GtkWidget *plbl = gtk_label_new("");
    gtk_label_set_xalign(GTK_LABEL(plbl), 0.0f);
    gtk_label_set_wrap(GTK_LABEL(plbl), TRUE);
    gtk_widget_add_css_class(plbl, "dim-label");
    gtk_widget_add_css_class(plbl, "caption");
    gtk_box_append(GTK_BOX(pbox), pbar);
    gtk_box_append(GTK_BOX(pbox), plbl);
    ui->progress_box = pbox;
    ui->progress_bar = GTK_PROGRESS_BAR(pbar);
    ui->progress_label = GTK_LABEL(plbl);
    gtk_box_append(GTK_BOX(vbox), pbox);

    gtk_list_box_row_set_child(GTK_LIST_BOX_ROW(hero_row), vbox);
    adw_preferences_group_add(hero_grp, hero_row);
    adw_preferences_page_add(ADW_PREFERENCES_PAGE(pref_page), hero_grp);

    /* 2. Available Updates Group */
    AdwPreferencesGroup *upd_grp = ADW_PREFERENCES_GROUP(adw_preferences_group_new());
    adw_preferences_group_set_title(upd_grp, "可用更新");
    gtk_widget_set_visible(GTK_WIDGET(upd_grp), FALSE);
    ui->updates_group = upd_grp;

    GtkWidget *notes_exp = adw_expander_row_new();
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(notes_exp), "更新说明");
    gtk_widget_set_visible(notes_exp, FALSE);
    GtkWidget *notes_row = adw_preferences_row_new();
    gtk_list_box_row_set_activatable(GTK_LIST_BOX_ROW(notes_row), FALSE);
    GtkWidget *notes_lbl = gtk_label_new("");
    gtk_label_set_xalign(GTK_LABEL(notes_lbl), 0.0f);
    gtk_label_set_wrap(GTK_LABEL(notes_lbl), TRUE);
    gtk_label_set_selectable(GTK_LABEL(notes_lbl), TRUE);
    gtk_widget_set_margin_top(notes_lbl, 10);
    gtk_widget_set_margin_bottom(notes_lbl, 10);
    gtk_widget_set_margin_start(notes_lbl, 14);
    gtk_widget_set_margin_end(notes_lbl, 14);
    gtk_list_box_row_set_child(GTK_LIST_BOX_ROW(notes_row), notes_lbl);
    adw_expander_row_add_row(ADW_EXPANDER_ROW(notes_exp), notes_row);
    adw_preferences_group_add(upd_grp, notes_exp);
    ui->notes_expander = ADW_EXPANDER_ROW(notes_exp);
    ui->notes_label = GTK_LABEL(notes_lbl);
    adw_preferences_page_add(ADW_PREFERENCES_PAGE(pref_page), upd_grp);

    /* 3. Live Log Group */
    AdwPreferencesGroup *log_grp = ADW_PREFERENCES_GROUP(adw_preferences_group_new());
    gtk_widget_set_visible(GTK_WIDGET(log_grp), FALSE);
    GtkWidget *log_exp = adw_expander_row_new();
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(log_exp), "执行日志");
    adw_expander_row_set_subtitle(ADW_EXPANDER_ROW(log_exp), "查看 pacman 下载、校验与刷写详情");

    GtkWidget *log_row = adw_preferences_row_new();
    gtk_list_box_row_set_activatable(GTK_LIST_BOX_ROW(log_row), FALSE);
    GtkWidget *sw = gtk_scrolled_window_new();
    gtk_widget_set_size_request(sw, -1, 200);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(sw),
                                   GTK_POLICY_AUTOMATIC, GTK_POLICY_AUTOMATIC);
    GtkWidget *tv = gtk_text_view_new();
    gtk_text_view_set_editable(GTK_TEXT_VIEW(tv), FALSE);
    gtk_text_view_set_cursor_visible(GTK_TEXT_VIEW(tv), FALSE);
    gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(tv), GTK_WRAP_WORD_CHAR);
    gtk_text_view_set_monospace(GTK_TEXT_VIEW(tv), TRUE);
    gtk_widget_set_margin_top(tv, 8);
    gtk_widget_set_margin_bottom(tv, 8);
    gtk_widget_set_margin_start(tv, 10);
    gtk_widget_set_margin_end(tv, 10);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(sw), tv);
    gtk_list_box_row_set_child(GTK_LIST_BOX_ROW(log_row), sw);
    adw_expander_row_add_row(ADW_EXPANDER_ROW(log_exp), log_row);
    adw_preferences_group_add(log_grp, log_exp);
    ui->log_group = log_grp;
    ui->log_expander = ADW_EXPANDER_ROW(log_exp);
    ui->log_view = GTK_TEXT_VIEW(tv);
    ui->log_buf = gtk_text_view_get_buffer(GTK_TEXT_VIEW(tv));
    adw_preferences_page_add(ADW_PREFERENCES_PAGE(pref_page), log_grp);

    /* 4. Installed TB Packages */
    AdwPreferencesGroup *inst_grp = ADW_PREFERENCES_GROUP(adw_preferences_group_new());
    adw_preferences_group_set_title(inst_grp, "设备组件");
    GtkWidget *inst_exp = adw_expander_row_new();
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(inst_exp), "已安装的 TB710FU 补丁包");
    adw_expander_row_set_subtitle(ADW_EXPANDER_ROW(inst_exp), "读取中…");
    adw_preferences_group_add(inst_grp, inst_exp);
    ui->installed_group = inst_grp;
    ui->installed_expander = ADW_EXPANDER_ROW(inst_exp);
    adw_preferences_page_add(ADW_PREFERENCES_PAGE(pref_page), inst_grp);

    /* 5. Preferences & Network Settings */
    AdwPreferencesGroup *cfg_grp = ADW_PREFERENCES_GROUP(adw_preferences_group_new());
    adw_preferences_group_set_title(cfg_grp, "更新与镜像设置");

    GtkWidget *auto_row = adw_switch_row_new();
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(auto_row), "定时后台检查更新");
    adw_action_row_set_subtitle(ADW_ACTION_ROW(auto_row),
                                "发现新版本时发送桌面通知，不会擅自自动安装");
    g_signal_connect(auto_row, "notify::active", G_CALLBACK(on_auto_check_changed), ui);
    ui->auto_check_row = ADW_SWITCH_ROW(auto_row);
    adw_preferences_group_add(cfg_grp, auto_row);

    GtkWidget *iv_row = adw_combo_row_new();
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(iv_row), "后台检查频率");
    const char *const iv_opts[] = {"每 6 小时", "每 12 小时", "每天", "每周", NULL};
    g_autoptr(GtkStringList) iv_model = gtk_string_list_new(iv_opts);
    adw_combo_row_set_model(ADW_COMBO_ROW(iv_row), G_LIST_MODEL(iv_model));
    g_signal_connect(iv_row, "notify::selected", G_CALLBACK(on_interval_changed), ui);
    ui->interval_row = ADW_COMBO_ROW(iv_row);
    adw_preferences_group_add(cfg_grp, iv_row);

    GtkWidget *m_row = adw_combo_row_new();
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(m_row), "GitHub 加速镜像");
    adw_action_row_set_subtitle(ADW_ACTION_ROW(m_row),
                                "优先走加速镜像拉取，失败时自动回退直连 GitHub");
    const char *const m_opts[] = {
        "ghfast.top 加速",
        "gh-proxy.com 加速",
        "直连 GitHub（默认）",
        "自定义加速前缀",
        NULL,
    };
    g_autoptr(GtkStringList) m_model = gtk_string_list_new(m_opts);
    adw_combo_row_set_model(ADW_COMBO_ROW(m_row), G_LIST_MODEL(m_model));
    g_signal_connect(m_row, "notify::selected", G_CALLBACK(on_mirror_combo_changed), ui);
    ui->mirror_combo = ADW_COMBO_ROW(m_row);
    adw_preferences_group_add(cfg_grp, m_row);

    GtkWidget *me_row = adw_entry_row_new();
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(me_row), "自定义加速前缀（如 https://ghfast.top/）");
    adw_entry_row_set_show_apply_button(ADW_ENTRY_ROW(me_row), TRUE);
    gtk_widget_set_visible(me_row, FALSE);
    g_signal_connect(me_row, "apply", G_CALLBACK(on_mirror_apply_clicked), ui);
    ui->mirror_entry = ADW_ENTRY_ROW(me_row);
    adw_preferences_group_add(cfg_grp, me_row);

    GtkWidget *repo_row = adw_action_row_new();
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(repo_row), "更新仓库地址");
    adw_action_row_set_subtitle(ADW_ACTION_ROW(repo_row), "deinthoedoka/tb710fu-update");
    adw_action_row_set_subtitle_selectable(ADW_ACTION_ROW(repo_row), TRUE);
    gtk_widget_add_css_class(repo_row, "property");
    ui->repo_info_row = ADW_ACTION_ROW(repo_row);
    adw_preferences_group_add(cfg_grp, repo_row);

    GtkWidget *sig_row = adw_action_row_new();
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(sig_row), "安全策略");
    adw_action_row_set_subtitle(ADW_ACTION_ROW(sig_row), "仅隔离同步 [tb710fu] 源");
    gtk_widget_add_css_class(sig_row, "property");
    ui->sig_info_row = ADW_ACTION_ROW(sig_row);
    adw_preferences_group_add(cfg_grp, sig_row);

    GtkWidget *bak_row = adw_action_row_new();
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(bak_row), "回滚引导镜像（boot.img）");
    adw_action_row_set_subtitle(ADW_ACTION_ROW(bak_row), "暂无备份");
    gtk_widget_set_visible(bak_row, FALSE);
    GtkWidget *rb_btn = gtk_button_new_with_label("回滚");
    gtk_widget_set_valign(rb_btn, GTK_ALIGN_CENTER);
    gtk_widget_add_css_class(rb_btn, "destructive-action");
    g_signal_connect(rb_btn, "clicked", G_CALLBACK(on_rollback_clicked), ui);
    adw_action_row_add_suffix(ADW_ACTION_ROW(bak_row), rb_btn);
    ui->boot_backup_row = ADW_ACTION_ROW(bak_row);
    adw_preferences_group_add(cfg_grp, bak_row);

    adw_preferences_page_add(ADW_PREFERENCES_PAGE(pref_page), cfg_grp);

    return toolbar;
}

static void open_updater_page(SystemPanelHook *hook) {
    if (!hook || !hook->alive)
        return;

    /* Avoid pushing duplicate subpage if already open */
    if (hook->page && hook->page->alive)
        return;

    UpdatePageUI *ui = g_new0(UpdatePageUI, 1);
    ui->hook = hook;
    ui->alive = true;
    ui->update_rows = g_ptr_array_new();
    ui->installed_rows = g_ptr_array_new();
    hook->page = ui;

    GtkWidget *content = build_updater_page_content(ui);
    GtkWidget *nav_ancestor = gtk_widget_get_ancestor(hook->panel, ADW_TYPE_NAVIGATION_VIEW);

    if (nav_ancestor && ADW_IS_NAVIGATION_VIEW(nav_ancestor)) {
        AdwNavigationPage *page = adw_navigation_page_new(content, "系统更新");
        adw_navigation_page_set_tag(page, "tb710fu-system-update");
        ui->nav_page = page;
        g_signal_connect(page, "destroy", G_CALLBACK(on_page_destroy), ui);
        adw_navigation_view_push(ADW_NAVIGATION_VIEW(nav_ancestor), page);
    } else {
        AdwDialog *dlg = adw_dialog_new();
        adw_dialog_set_title(dlg, "系统更新");
        adw_dialog_set_content_width(dlg, 560);
        adw_dialog_set_content_height(dlg, 640);
        adw_dialog_set_child(dlg, content);
        ui->fallback_dialog = dlg;
        ui->nav_page = ADW_NAVIGATION_PAGE(content);
        g_signal_connect(dlg, "destroy", G_CALLBACK(on_page_destroy), ui);
        adw_dialog_present(dlg, hook->panel);
    }

    start_subscription(ui);
}

/* ---------- CcSystemPanel entry row injection ---------- */

static void apply_status_to_entry(SystemPanelHook *hook, JsonObject *root, const char *err) {
    if (!hook || !hook->alive)
        return;
    if (err || !root || !json_bool_or(root, "ok", true)) {
        adw_action_row_set_subtitle(hook->entry_row, "点击检查 TB710FU 设备补丁与内核更新");
        gtk_widget_set_visible(GTK_WIDGET(hook->badge_label), FALSE);
        return;
    }

    bool reboot_req = json_bool_or(root, "reboot_required", false);
    JsonObject *st = json_object_has_member(root, "state")
        ? json_object_get_object_member(root, "state") : NULL;
    int upd_count = 0;
    if (st && json_object_has_member(st, "updates")) {
        JsonArray *arr = json_object_get_array_member(st, "updates");
        if (arr)
            upd_count = (int)json_array_get_length(arr);
    }
    const char *kernel = json_str_or(root, "kernel", "");
    const char *last_st = st ? json_str_or(st, "last_check_status", "never") : "never";

    if (reboot_req) {
        adw_action_row_set_subtitle(hook->entry_row, "已安装新引导镜像，需要重启以生效");
        gtk_label_set_text(hook->badge_label, "需重启");
        gtk_widget_remove_css_class(GTK_WIDGET(hook->badge_label), "accent");
        gtk_widget_add_css_class(GTK_WIDGET(hook->badge_label), "warning");
        gtk_widget_set_visible(GTK_WIDGET(hook->badge_label), TRUE);
    } else if (upd_count > 0) {
        g_autofree char *sub = g_strdup_printf("发现 %d 个可用设备更新（来自 tb710fu-update）", upd_count);
        g_autofree char *badge = g_strdup_printf("%d", upd_count);
        adw_action_row_set_subtitle(hook->entry_row, sub);
        gtk_label_set_text(hook->badge_label, badge);
        gtk_widget_remove_css_class(GTK_WIDGET(hook->badge_label), "warning");
        gtk_widget_add_css_class(GTK_WIDGET(hook->badge_label), "accent");
        gtk_widget_set_visible(GTK_WIDGET(hook->badge_label), TRUE);
    } else if (g_strcmp0(last_st, "ok") == 0) {
        g_autofree char *sub = g_strdup_printf("已是最新 · 内核 %s", kernel);
        adw_action_row_set_subtitle(hook->entry_row, sub);
        gtk_widget_set_visible(GTK_WIDGET(hook->badge_label), FALSE);
    } else {
        g_autofree char *sub = g_strdup_printf("从 GitHub Releases 检查补丁与内核更新 · %s", kernel);
        adw_action_row_set_subtitle(hook->entry_row, sub);
        gtk_widget_set_visible(GTK_WIDGET(hook->badge_label), FALSE);
    }
}

static void on_entry_status_reply(JsonObject *root, const char *err, gpointer user_data) {
    SystemPanelHook *hook = (SystemPanelHook *)user_data;
    apply_status_to_entry(hook, root, err);
}

static gboolean on_entry_poll(gpointer user_data) {
    SystemPanelHook *hook = (SystemPanelHook *)user_data;
    if (!hook || !hook->alive)
        return G_SOURCE_REMOVE;
    send_json_request("{\"cmd\":\"status\"}\n", on_entry_status_reply, hook);
    return G_SOURCE_CONTINUE;
}

static void on_entry_row_activated(AdwActionRow *row, gpointer user_data) {
    (void)row;
    SystemPanelHook *hook = (SystemPanelHook *)user_data;
    open_updater_page(hook);
}

static gboolean check_auto_open_subpage_cb(gpointer user_data) {
    SystemPanelHook *hook = (SystemPanelHook *)user_data;
    if (!hook || !hook->alive)
        return G_SOURCE_REMOVE;
    const char *rt = g_get_user_runtime_dir();
    if (!rt)
        return G_SOURCE_REMOVE;
    g_autofree char *flag = g_build_filename(rt, "tb-updater-open-subpage", NULL);
    if (g_file_test(flag, G_FILE_TEST_EXISTS)) {
        unlink(flag);
        open_updater_page(hook);
    }
    return G_SOURCE_REMOVE;
}

static void hook_destroy(gpointer data) {
    SystemPanelHook *hook = (SystemPanelHook *)data;
    if (!hook)
        return;
    hook->alive = false;
    if (hook->poll_id) {
        g_source_remove(hook->poll_id);
        hook->poll_id = 0;
    }
    if (hook->page)
        hook->page->hook = NULL;
    g_free(hook);
}

static AdwPreferencesPage *find_preferences_page(GtkWidget *root) {
    if (!root)
        return NULL;
    if (ADW_IS_PREFERENCES_PAGE(root))
        return ADW_PREFERENCES_PAGE(root);
    for (GtkWidget *c = gtk_widget_get_first_child(root); c; c = gtk_widget_get_next_sibling(c)) {
        AdwPreferencesPage *found = find_preferences_page(c);
        if (found)
            return found;
    }
    return NULL;
}

static void inject_into_system_panel(GtkWidget *panel) {
    if (g_object_get_data(G_OBJECT(panel), UPDATER_INJECT_KEY))
        return;

    AdwPreferencesPage *pref_page = find_preferences_page(panel);
    if (!pref_page)
        return;

    SystemPanelHook *hook = g_new0(SystemPanelHook, 1);
    hook->panel = panel;
    hook->alive = true;

    AdwPreferencesGroup *grp = ADW_PREFERENCES_GROUP(adw_preferences_group_new());
    adw_preferences_group_set_title(grp, "TB710FU 设备更新");

    GtkWidget *row = adw_action_row_new();
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(row), "系统更新");
    adw_action_row_set_subtitle(ADW_ACTION_ROW(row), "从 GitHub Releases 检查补丁与内核更新");
    gtk_list_box_row_set_activatable(GTK_LIST_BOX_ROW(row), TRUE);

    GtkWidget *prefix_icon = gtk_image_new_from_icon_name("software-update-available-symbolic");
    adw_action_row_add_prefix(ADW_ACTION_ROW(row), prefix_icon);

    GtkWidget *badge = gtk_label_new("");
    gtk_widget_set_valign(badge, GTK_ALIGN_CENTER);
    gtk_widget_add_css_class(badge, "numeric");
    gtk_widget_add_css_class(badge, "heading");
    gtk_widget_set_visible(badge, FALSE);
    adw_action_row_add_suffix(ADW_ACTION_ROW(row), badge);

    GtkWidget *arrow = gtk_image_new_from_icon_name("go-next-symbolic");
    gtk_widget_set_valign(arrow, GTK_ALIGN_CENTER);
    adw_action_row_add_suffix(ADW_ACTION_ROW(row), arrow);

    g_signal_connect(row, "activated", G_CALLBACK(on_entry_row_activated), hook);
    adw_preferences_group_add(grp, row);
    adw_preferences_page_add(pref_page, grp);

    hook->entry_group = grp;
    hook->entry_row = ADW_ACTION_ROW(row);
    hook->badge_label = GTK_LABEL(badge);

    g_object_set_data_full(G_OBJECT(panel), UPDATER_INJECT_KEY, hook, hook_destroy);

    send_json_request("{\"cmd\":\"status\"}\n", on_entry_status_reply, hook);
    hook->poll_id = g_timeout_add_seconds(15, on_entry_poll, hook);
    g_idle_add(check_auto_open_subpage_cb, hook);
}

/* ---------- Widget Tree Watcher & LD_PRELOAD Hook ---------- */

static void walk_widget_tree(GtkWidget *w) {
    if (!w)
        return;
    const char *tname = G_OBJECT_TYPE_NAME(w);
    if (tname && g_strcmp0(tname, "CcSystemPanel") == 0) {
        inject_into_system_panel(w);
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
