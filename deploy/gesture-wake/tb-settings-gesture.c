/*
 * TB710FU Double Tap Gesture Settings integration for GNOME Control Center
 * (GTK4 + Libadwaita).
 *
 * Loaded via LD_PRELOAD from /usr/local/bin/gnome-control-center wrapper
 * (chains cleanly alongside libtb-settings-face.so / libtb-settings-edge.so /
 * libtb-settings-updater.so via RTLD_NEXT).
 *
 * Watches for CcMousePanel ("Settings -> Mouse & Touchpad") and injects a
 * native AdwPreferencesGroup "双击手势":
 *   - 双击亮屏  (gsettings wake-enabled + tb-gesture-wake control socket
 *                SET wake 0|1 -> kernel /proc/gesture_control and panel
 *                gesture_keepalive module param)
 *   - 双击熄屏  (gsettings sleep-enabled; desktop double-tap is executed by
 *                the tb-double-tap@tb710fu shell extension via SLEEP)
 *   - status row (daemon reachable / kernel gesture module state)
 */

#define _GNU_SOURCE
#include <adwaita.h>
#include <dlfcn.h>
#include <gio/gio.h>
#include <gio/gunixsocketaddress.h>
#include <gtk/gtk.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#define GESTURE_INJECT_KEY "tb-gesture-injected"
#define GESTURE_SOCK_PATH "/run/tb-gesture-wake/control.sock"
#define GESTURE_SCHEMA_ID "org.gnome.shell.extensions.tb-double-tap"
#define KEEPALIVE_PARAM \
    "/sys/module/panel_nt36532_wqhd_dual_dsi_dsc/parameters/gesture_keepalive"
#define GESTURE_PROC "/proc/gesture_control"

typedef struct {
    GtkWidget *panel;
    AdwPreferencesPage *page;

    AdwSwitchRow *wake_row;
    AdwSwitchRow *sleep_row;
    AdwActionRow *status_row;

    GSettings *settings;
    bool syncing;
    bool have_daemon_state;
    bool daemon_wake;
    bool daemon_reachable;
    bool kernel_keepalive;
    guint poll_id;
} GestureUI;

static void update_status_row(GestureUI *ui);

/* ---------- gsettings helpers ---------- */

static GSettings *gesture_settings(void) {
    static GSettings *cached = NULL;
    if (cached)
        return cached;

    GSettingsSchemaSource *src = g_settings_schema_source_get_default();
    if (!src)
        return NULL;
    GSettingsSchema *schema =
        g_settings_schema_source_lookup(src, GESTURE_SCHEMA_ID, TRUE);
    if (!schema)
        return NULL; /* schema not installed yet */
    g_settings_schema_unref(schema);
    cached = g_settings_new(GESTURE_SCHEMA_ID);
    return cached;
}

static bool gs_get_bool(const char *key, bool fallback) {
    GSettings *s = gesture_settings();
    if (!s)
        return fallback;
    return g_settings_get_boolean(s, key);
}

static void gs_set_bool(const char *key, bool value) {
    GSettings *s = gesture_settings();
    if (!s)
        return;
    g_settings_set_boolean(s, key, value);
}

/* ---------- control socket ---------- */

typedef struct {
    GtkWidget *panel; /* strong ref keeps GestureUI (attached to panel) alive */
    char *request;
    GCancellable *cancel;
} SocketJob;

static void socket_job_free(SocketJob *job) {
    if (!job)
        return;
    if (job->cancel)
        g_object_unref(job->cancel);
    if (job->panel)
        g_object_unref(job->panel);
    g_free(job->request);
    g_free(job);
}

static void on_socket_reply(GSocketClient *client, GAsyncResult *res,
                            gpointer user_data) {
    SocketJob *job = user_data;
    GestureUI *ui = NULL;
    char *reply = NULL;
    GError *error = NULL;

    GSocketConnection *conn = g_socket_client_connect_finish(client, res, &error);
    if (!conn) {
        g_clear_error(&error);
        socket_job_free(job);
        g_object_unref(client);
        return;
    }

    /* GestureUI is attached to the panel via g_object_set_data_full; a strong
     * panel ref means: if the data key is gone the UI was already freed. */
    if (job->panel)
        ui = g_object_get_data(G_OBJECT(job->panel), GESTURE_INJECT_KEY);

    GOutputStream *out = g_io_stream_get_output_stream(G_IO_STREAM(conn));
    GDataInputStream *din = g_data_input_stream_new(
        g_io_stream_get_input_stream(G_IO_STREAM(conn)));
    size_t len = strlen(job->request);
    g_output_stream_write_all(out, job->request, len, NULL, NULL, &error);
    if (!error)
        g_output_stream_write_all(out, "\n", 1, NULL, NULL, &error);
    if (!error)
        reply = g_data_input_stream_read_line_utf8(din, NULL, NULL, &error);
    g_object_unref(din);
    g_io_stream_close(G_IO_STREAM(conn), NULL, NULL);
    g_object_unref(conn);

    if (ui && !g_cancellable_is_cancelled(job->cancel)) {
        ui->daemon_reachable = (reply != NULL);
        ui->have_daemon_state = true;
        if (reply) {
            if (strstr(reply, "\"wake\":true") || strstr(reply, "\"wake\": true"))
                ui->daemon_wake = true;
            else if (strstr(reply, "\"wake\":false") || strstr(reply, "\"wake\": false"))
                ui->daemon_wake = false;
            if (strstr(reply, "\"keepalive\":true") ||
                strstr(reply, "\"keepalive\": true"))
                ui->kernel_keepalive = true;
            else if (strstr(reply, "\"keepalive\":false") ||
                     strstr(reply, "\"keepalive\": false"))
                ui->kernel_keepalive = false;
        }
        if (ui->status_row && gtk_widget_get_mapped(GTK_WIDGET(ui->panel)))
            update_status_row(ui);
    }

    g_free(reply);
    g_clear_error(&error);
    socket_job_free(job);
    g_object_unref(client);
}

static void send_command(GtkWidget *panel, const char *request) {
    SocketJob *job = g_new0(SocketJob, 1);
    job->panel = g_object_ref(panel);
    job->request = g_strdup(request);
    job->cancel = g_cancellable_new();

    GSocketClient *client = g_socket_client_new();
    g_socket_client_set_timeout(client, 2);
    GSocketAddress *addr = g_unix_socket_address_new(GESTURE_SOCK_PATH);
    g_socket_client_connect_async(
        client, G_SOCKET_CONNECTABLE(addr), job->cancel,
        (GAsyncReadyCallback)on_socket_reply, job);
    g_object_unref(addr);
}

/* ---------- status row ---------- */

static void update_status_row(GestureUI *ui) {
    if (!ui->status_row)
        return;
    GString *s = g_string_new("");

    if (!ui->daemon_reachable && ui->have_daemon_state)
        g_string_printf(s, "守护进程未运行（tb-gesture-wake.service）；开关仍会写入用户配置");
    else if (!ui->have_daemon_state)
        g_string_printf(s, "正在连接守护进程…");
    else
        g_string_printf(s, "双击亮屏%s", ui->daemon_wake ? "已生效" : "已关闭");

    if (!g_file_test(GESTURE_PROC, G_FILE_TEST_EXISTS))
        g_string_append_printf(s, "；内核手势节点缺失");
    else if (!ui->kernel_keepalive && !g_file_test(KEEPALIVE_PARAM, G_FILE_TEST_EXISTS))
        g_string_append_printf(s, "；重启后加载新内核模块，双击亮屏才会生效");
    adw_action_row_set_subtitle(ui->status_row, s->str);
    g_string_free(s, TRUE);
}

static gboolean poll_status(gpointer user_data) {
    GestureUI *ui = user_data;
    if (!ui->panel || !G_OBJECT(ui->panel))
        return G_SOURCE_CONTINUE;
    if (!gtk_widget_get_mapped(GTK_WIDGET(ui->panel)))
        return G_SOURCE_CONTINUE;
    send_command(ui->panel, "GET");
    return G_SOURCE_CONTINUE;
}

/* ---------- switches ---------- */

static void on_wake_switch(AdwSwitchRow *row, GParamSpec *pspec, gpointer user_data) {
    GestureUI *ui = user_data;
    (void)pspec;
    if (ui->syncing)
        return;
    bool active = adw_switch_row_get_active(row);
    gs_set_bool("wake-enabled", active);
    ui->daemon_wake = active;
    char *cmd = g_strdup_printf("SET wake %d", active ? 1 : 0);
    send_command(GTK_WIDGET(ui->panel), cmd);
    g_free(cmd);
    update_status_row(ui);
}

static void on_sleep_switch(AdwSwitchRow *row, GParamSpec *pspec, gpointer user_data) {
    GestureUI *ui = user_data;
    (void)pspec;
    if (ui->syncing)
        return;
    bool active = adw_switch_row_get_active(row);
    gs_set_bool("sleep-enabled", active);
}

static void apply_state_to_ui(GestureUI *ui) {
    ui->syncing = true;
    adw_switch_row_set_active(ui->wake_row,
                              gs_get_bool("wake-enabled", true));
    adw_switch_row_set_active(ui->sleep_row,
                              gs_get_bool("sleep-enabled", true));
    ui->syncing = false;
    update_status_row(ui);
}

/* ---------- injection ---------- */

static AdwPreferencesPage *find_main_preferences_page(GtkWidget *root) {
    if (!root)
        return NULL;
    if (ADW_IS_PREFERENCES_PAGE(root))
        return ADW_PREFERENCES_PAGE(root);
    for (GtkWidget *c = gtk_widget_get_first_child(root); c;
         c = gtk_widget_get_next_sibling(c)) {
        AdwPreferencesPage *found = find_main_preferences_page(c);
        if (found)
            return found;
    }
    return NULL;
}

static void gesture_ui_free(gpointer data) {
    GestureUI *ui = data;
    if (ui->poll_id) {
        g_source_remove(ui->poll_id);
        ui->poll_id = 0;
    }
    if (ui->settings)
        g_object_unref(ui->settings);
    g_free(ui);
}

static void inject_into_mouse_panel(GtkWidget *panel) {
    AdwPreferencesPage *page = find_main_preferences_page(panel);
    if (!page) {
        g_warning("tb-gesture: CcMousePanel found but no AdwPreferencesPage");
        return;
    }

    GestureUI *ui = g_new0(GestureUI, 1);
    ui->panel = panel;
    ui->page = page;
    ui->kernel_keepalive = g_file_test(KEEPALIVE_PARAM, G_FILE_TEST_EXISTS);

    AdwPreferencesGroup *grp = ADW_PREFERENCES_GROUP(adw_preferences_group_new());
    adw_preferences_group_set_title(grp, "双击手势");
    adw_preferences_group_set_description(
        grp, "屏幕熄灭后双击点亮；桌面空白处双击立即锁屏熄屏");

    GtkWidget *wake_row = adw_switch_row_new();
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(wake_row), "双击亮屏");
    adw_action_row_set_subtitle(ADW_ACTION_ROW(wake_row),
                                "熄屏或挂起后在屏幕上双击唤醒（内核手势，重启后生效）");
    ui->wake_row = ADW_SWITCH_ROW(wake_row);
    g_signal_connect(wake_row, "notify::active", G_CALLBACK(on_wake_switch), ui);
    adw_preferences_group_add(grp, wake_row);

    GtkWidget *sleep_row = adw_switch_row_new();
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(sleep_row), "双击熄屏");
    adw_action_row_set_subtitle(ADW_ACTION_ROW(sleep_row),
                                "在桌面（无应用窗口）双击立即锁屏并关闭屏幕；"
                                "图标上双击会同时打开文件");
    ui->sleep_row = ADW_SWITCH_ROW(sleep_row);
    g_signal_connect(sleep_row, "notify::active", G_CALLBACK(on_sleep_switch), ui);
    adw_preferences_group_add(grp, sleep_row);

    GtkWidget *status_row = adw_action_row_new();
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(status_row), "状态");
    ui->status_row = ADW_ACTION_ROW(status_row);
    adw_preferences_group_add(grp, status_row);

    adw_preferences_page_add(page, grp);

    g_object_set_data_full(G_OBJECT(panel), GESTURE_INJECT_KEY, ui,
                           gesture_ui_free);
    apply_state_to_ui(ui);
    send_command(ui->panel, "GET");
    ui->poll_id = g_timeout_add_seconds(3, poll_status, ui);
}

/* ---------- widget tree watcher & LD_PRELOAD hook ---------- */

static void walk_widget_tree(GtkWidget *w) {
    if (!w)
        return;
    const char *tname = G_OBJECT_TYPE_NAME(w);
    if (tname && g_strcmp0(tname, "CcMousePanel") == 0) {
        if (g_object_get_data(G_OBJECT(w), GESTURE_INJECT_KEY))
            return;
        inject_into_mouse_panel(w);
        return;
    }
    for (GtkWidget *c = gtk_widget_get_first_child(w); c;
         c = gtk_widget_get_next_sibling(c)) {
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
