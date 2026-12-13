/*
 * TB710FU Face Unlock Settings integration for GNOME Control Center (GTK4 + Libadwaita).
 *
 * Loaded via LD_PRELOAD from /usr/local/bin/gnome-control-center wrapper.
 * Watches for CcScreenPage ("Privacy & Security -> Screen Lock") and injects
 * native AdwPreferencesGroup widgets for configuring and enrolling faces via
 * $XDG_RUNTIME_DIR/tb-face-unlock.sock.
 */

#define _GNU_SOURCE
#include <adwaita.h>
#include <dlfcn.h>
#include <gio/gio.h>
#include <gio/gunixsocketaddress.h>
#include <gtk/gtk.h>
#include <json-glib/json-glib.h>
#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FACE_INJECT_KEY "tb-face-unlock-injected"

static const double THRESHOLD_PRESETS[3] = {0.36, 0.42, 0.50};

typedef struct _FaceSettingsUI FaceSettingsUI;
typedef struct _EnrollDialogCtx EnrollDialogCtx;

struct _FaceSettingsUI {
    GtkWidget *screen_page;
    AdwPreferencesPage *pref_page;
    AdwPreferencesGroup *main_group;
    AdwPreferencesGroup *faces_group;

    AdwSwitchRow *enabled_row;
    AdwSwitchRow *direct_row;
    AdwSwitchRow *pam_enabled_row;
    AdwComboRow *strictness_row;
    AdwActionRow *enroll_row;
    AdwActionRow *test_row;
    GtkWidget *test_btn;

    GPtrArray *face_rows; /* GtkWidget* owned by faces_group */
    int face_count;
    bool syncing_ui;
    bool alive;

    GCancellable *test_cancel;
    GSocketConnection *test_conn;
};

struct _EnrollDialogCtx {
    FaceSettingsUI *ui;
    AdwDialog *dialog;
    GtkPicture *picture;
    AdwEntryRow *name_row;
    GtkProgressBar *progress;
    GtkLabel *hint_label;
    GtkButton *start_btn;
    GtkButton *cancel_btn;

    GCancellable *cancellable;
    GSocketConnection *conn;
    bool active;
    bool closed;
};

static char *get_socket_path(void) {
    const char *rt = g_get_user_runtime_dir();
    return g_build_filename(rt ? rt : "/tmp", "tb-face-unlock.sock", NULL);
}

static void send_fire_and_forget_cancel(void) {
    g_autofree char *path = get_socket_path();
    g_autoptr(GSocketClient) client = g_socket_client_new();
    g_autoptr(GSocketAddress) addr = g_unix_socket_address_new(path);
    g_autoptr(GSocketConnection) conn =
        g_socket_client_connect(client, G_SOCKET_CONNECTABLE(addr), NULL, NULL);
    if (!conn)
        return;
    GOutputStream *out = g_io_stream_get_output_stream(G_IO_STREAM(conn));
    const char *msg = "{\"cmd\":\"cancel\"}\n";
    g_output_stream_write_all(out, msg, strlen(msg), NULL, NULL, NULL);
    g_io_stream_close(G_IO_STREAM(conn), NULL, NULL);
}

/* ---------- Async one-shot JSON request helper ---------- */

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

    JsonNode *root_node = json_parser_get_root(parser);
    JsonObject *obj =
        (root_node && JSON_NODE_HOLDS_OBJECT(root_node)) ? json_node_get_object(root_node) : NULL;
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
            r->cb(NULL, err ? err->message : "无法连接到人脸识别服务", r->user_data);
        oneshot_free(r);
        return;
    }

    GOutputStream *out = g_io_stream_get_output_stream(G_IO_STREAM(r->conn));
    if (!g_output_stream_write_all(out, r->payload, strlen(r->payload), NULL, NULL, &err)) {
        if (r->cb)
            r->cb(NULL, err ? err->message : "发送命令失败", r->user_data);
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

    g_autofree char *path = get_socket_path();
    g_autoptr(GSocketClient) client = g_socket_client_new();
    g_autoptr(GSocketAddress) addr = g_unix_socket_address_new(path);
    g_socket_client_connect_async(client, G_SOCKET_CONNECTABLE(addr), NULL, oneshot_on_connected, r);
}

/* ---------- Forward declarations ---------- */

static void refresh_state(FaceSettingsUI *ui);
static void open_enroll_dialog(FaceSettingsUI *ui);
static void start_test_verify(FaceSettingsUI *ui);
static void stop_test_verify(FaceSettingsUI *ui, bool notify_daemon);

/* ---------- Delete face callback ---------- */

typedef struct {
    FaceSettingsUI *ui;
    char *face_id;
} DeleteFaceData;

static void delete_face_data_free(gpointer p, GClosure *closure) {
    (void)closure;
    DeleteFaceData *d = (DeleteFaceData *)p;
    g_free(d->face_id);
    g_free(d);
}

static void apply_state_reply(JsonObject *root, const char *err, gpointer user_data);

static void on_delete_face_clicked(GtkButton *btn, gpointer user_data) {
    (void)btn;
    DeleteFaceData *d = (DeleteFaceData *)user_data;
    if (!d || !d->ui || !d->ui->alive)
        return;

    g_autoptr(JsonBuilder) b = json_builder_new();
    json_builder_begin_object(b);
    json_builder_set_member_name(b, "cmd");
    json_builder_add_string_value(b, "delete_face");
    json_builder_set_member_name(b, "id");
    json_builder_add_string_value(b, d->face_id);
    json_builder_end_object(b);

    g_autoptr(JsonGenerator) gen = json_generator_new();
    g_autoptr(JsonNode) node = json_builder_get_root(b);
    json_generator_set_root(gen, node);
    g_autofree char *raw = json_generator_to_data(gen, NULL);
    g_autofree char *line = g_strconcat(raw, "\n", NULL);

    send_json_request(line, apply_state_reply, d->ui);
}

/* ---------- Rebuild faces list ---------- */

static void clear_face_rows(FaceSettingsUI *ui) {
    for (guint i = 0; i < ui->face_rows->len; i++) {
        GtkWidget *w = g_ptr_array_index(ui->face_rows, i);
        adw_preferences_group_remove(ui->faces_group, w);
    }
    g_ptr_array_set_size(ui->face_rows, 0);
}

static int threshold_to_index(double th) {
    int best = 1;
    double best_diff = 1e9;
    for (int i = 0; i < 3; i++) {
        double d = fabs(th - THRESHOLD_PRESETS[i]);
        if (d < best_diff) {
            best_diff = d;
            best = i;
        }
    }
    return best;
}

static void apply_state_reply(JsonObject *root, const char *err, gpointer user_data) {
    FaceSettingsUI *ui = (FaceSettingsUI *)user_data;
    if (!ui || !ui->alive)
        return;

    if (!root || err) {
        adw_preferences_group_set_description(
            ui->main_group, "人脸识别服务未连接，请确认 tb-face-daemon 用户服务已启动");
        return;
    }

    adw_preferences_group_set_description(
        ui->main_group, "使用前置摄像头进行锁屏解锁或系统授权认证，两项功能可独立开关");

    ui->syncing_ui = true;

    if (json_object_has_member(root, "config")) {
        JsonObject *cfg = json_object_get_object_member(root, "config");
        if (cfg) {
            bool enabled = json_object_has_member(cfg, "enabled")
                               ? json_object_get_boolean_member(cfg, "enabled")
                               : true;
            bool direct = json_object_has_member(cfg, "direct_unlock")
                              ? json_object_get_boolean_member(cfg, "direct_unlock")
                              : true;
            bool pam_enabled = json_object_has_member(cfg, "pam_enabled")
                                   ? json_object_get_boolean_member(cfg, "pam_enabled")
                                   : true;
            double th = json_object_has_member(cfg, "threshold")
                            ? json_object_get_double_member(cfg, "threshold")
                            : 0.42;

            adw_switch_row_set_active(ui->enabled_row, enabled);
            adw_switch_row_set_active(ui->direct_row, direct);
            gtk_widget_set_sensitive(GTK_WIDGET(ui->direct_row), enabled);
            adw_switch_row_set_active(ui->pam_enabled_row, pam_enabled);
            adw_combo_row_set_selected(ui->strictness_row, (guint)threshold_to_index(th));
        }
    }

    clear_face_rows(ui);
    ui->face_count = 0;

    if (json_object_has_member(root, "faces")) {
        JsonArray *arr = json_object_get_array_member(root, "faces");
        guint n = arr ? json_array_get_length(arr) : 0;
        ui->face_count = (int)n;
        for (guint i = 0; i < n; i++) {
            JsonObject *f = json_array_get_object_element(arr, i);
            if (!f)
                continue;
            const char *fid =
                json_object_has_member(f, "id") ? json_object_get_string_member(f, "id") : "";
            const char *name =
                json_object_has_member(f, "name") ? json_object_get_string_member(f, "name") : "人脸";
            const char *created = json_object_has_member(f, "created_at")
                                      ? json_object_get_string_member(f, "created_at")
                                      : "";
            gint64 samples = json_object_has_member(f, "samples")
                                 ? json_object_get_int_member(f, "samples")
                                 : 0;

            GtkWidget *row = adw_action_row_new();
            adw_preferences_row_set_title(ADW_PREFERENCES_ROW(row), name);
            g_autofree char *sub = g_strdup_printf("%s · %lld 个样本",
                                                   created[0] ? created : "已录入",
                                                   (long long)samples);
            adw_action_row_set_subtitle(ADW_ACTION_ROW(row), sub);

            GtkWidget *avatar = gtk_image_new_from_icon_name("avatar-default-symbolic");
            adw_action_row_add_prefix(ADW_ACTION_ROW(row), avatar);

            GtkWidget *del_btn = gtk_button_new_from_icon_name("user-trash-symbolic");
            gtk_widget_set_valign(del_btn, GTK_ALIGN_CENTER);
            gtk_widget_add_css_class(del_btn, "flat");
            gtk_widget_add_css_class(del_btn, "destructive-action");
            gtk_widget_set_tooltip_text(del_btn, "删除此人脸数据");

            DeleteFaceData *d = g_new0(DeleteFaceData, 1);
            d->ui = ui;
            d->face_id = g_strdup(fid);
            g_signal_connect_data(del_btn, "clicked", G_CALLBACK(on_delete_face_clicked), d,
                                  delete_face_data_free, 0);

            adw_action_row_add_suffix(ADW_ACTION_ROW(row), del_btn);
            adw_preferences_group_add(ui->faces_group, row);
            g_ptr_array_add(ui->face_rows, row);
        }
    }

    if (ui->face_count == 0) {
        GtkWidget *empty_row = adw_action_row_new();
        adw_preferences_row_set_title(ADW_PREFERENCES_ROW(empty_row), "尚未录入人脸");
        adw_action_row_set_subtitle(ADW_ACTION_ROW(empty_row),
                                    "点击上方“录入新人脸”后即可用于锁屏解锁和系统授权");
        adw_preferences_group_add(ui->faces_group, empty_row);
        g_ptr_array_add(ui->face_rows, empty_row);
    }

    gtk_widget_set_sensitive(GTK_WIDGET(ui->test_row), ui->face_count > 0);
    ui->syncing_ui = false;
}

static void refresh_state(FaceSettingsUI *ui) {
    if (!ui || !ui->alive)
        return;
    send_json_request("{\"cmd\":\"get_state\"}\n", apply_state_reply, ui);
}

/* ---------- Config toggle handlers ---------- */

static void push_config_update(FaceSettingsUI *ui) {
    if (!ui || !ui->alive || ui->syncing_ui)
        return;

    bool enabled = adw_switch_row_get_active(ui->enabled_row);
    bool direct = adw_switch_row_get_active(ui->direct_row);
    bool pam_enabled = adw_switch_row_get_active(ui->pam_enabled_row);
    gtk_widget_set_sensitive(GTK_WIDGET(ui->direct_row), enabled);
    guint idx = adw_combo_row_get_selected(ui->strictness_row);
    if (idx >= 3)
        idx = 1;
    double th = THRESHOLD_PRESETS[idx];

    g_autofree char *line = g_strdup_printf(
        "{\"cmd\":\"set_config\",\"enabled\":%s,\"direct_unlock\":%s,\"pam_enabled\":%s,\"threshold\":%.2f}\n",
        enabled ? "true" : "false", direct ? "true" : "false", pam_enabled ? "true" : "false", th);
    send_json_request(line, apply_state_reply, ui);
}

static void on_switch_notify(GObject *obj, GParamSpec *pspec, gpointer user_data) {
    (void)obj;
    (void)pspec;
    push_config_update((FaceSettingsUI *)user_data);
}

static void on_combo_notify(GObject *obj, GParamSpec *pspec, gpointer user_data) {
    (void)obj;
    (void)pspec;
    push_config_update((FaceSettingsUI *)user_data);
}

/* ---------- Test verification flow ---------- */

static void stop_test_verify(FaceSettingsUI *ui, bool notify_daemon) {
    if (!ui)
        return;
    if (ui->test_cancel) {
        g_cancellable_cancel(ui->test_cancel);
        g_clear_object(&ui->test_cancel);
    }
    if (ui->test_conn) {
        g_io_stream_close(G_IO_STREAM(ui->test_conn), NULL, NULL);
        g_clear_object(&ui->test_conn);
    }
    if (notify_daemon)
        send_fire_and_forget_cancel();
    if (ui->alive && ui->test_btn) {
        gtk_button_set_label(GTK_BUTTON(ui->test_btn), "测试");
        gtk_widget_set_sensitive(ui->test_btn, true);
    }
}

static void test_read_next_line(GDataInputStream *din, FaceSettingsUI *ui);

static void test_on_line(GObject *src, GAsyncResult *res, gpointer user_data) {
    FaceSettingsUI *ui = (FaceSettingsUI *)user_data;
    g_autoptr(GError) err = NULL;
    gsize len = 0;
    g_autofree char *line = g_data_input_stream_read_line_finish_utf8(
        G_DATA_INPUT_STREAM(src), res, &len, &err);

    if (!ui->alive)
        return;

    if (!line) {
        if (!err || !g_error_matches(err, G_IO_ERROR, G_IO_ERROR_CANCELLED)) {
            stop_test_verify(ui, false);
        }
        return;
    }

    g_autoptr(JsonParser) parser = json_parser_new();
    if (json_parser_load_from_data(parser, line, (gssize)len, NULL)) {
        JsonNode *node = json_parser_get_root(parser);
        JsonObject *obj = (node && JSON_NODE_HOLDS_OBJECT(node)) ? json_node_get_object(node) : NULL;
        const char *ev = (obj && json_object_has_member(obj, "event"))
                             ? json_object_get_string_member(obj, "event")
                             : "";

        if (g_strcmp0(ev, "scanning") == 0) {
            adw_action_row_set_subtitle(ui->test_row, "正在打开前置摄像头识别…");
        } else if (g_strcmp0(ev, "face_found") == 0) {
            double sc = json_object_has_member(obj, "score")
                            ? json_object_get_double_member(obj, "score")
                            : 0.0;
            g_autofree char *msg = g_strdup_printf("检测到人脸，正在比对（当前相似度 %.2f）…", sc);
            adw_action_row_set_subtitle(ui->test_row, msg);
        } else if (g_strcmp0(ev, "matched") == 0) {
            const char *name = json_object_has_member(obj, "face_name")
                                   ? json_object_get_string_member(obj, "face_name")
                                   : "已验证";
            double sc = json_object_has_member(obj, "score")
                            ? json_object_get_double_member(obj, "score")
                            : 0.0;
            g_autofree char *msg = g_strdup_printf("识别通过：%s（相似度 %.2f）", name, sc);
            adw_action_row_set_subtitle(ui->test_row, msg);
            stop_test_verify(ui, false);
            return;
        } else if (g_strcmp0(ev, "timeout") == 0) {
            double sc = json_object_has_member(obj, "best_score")
                            ? json_object_get_double_member(obj, "best_score")
                            : 0.0;
            g_autofree char *msg = g_strdup_printf("未匹配到已录入人脸（最高相似度 %.2f）", sc);
            adw_action_row_set_subtitle(ui->test_row, msg);
            stop_test_verify(ui, false);
            return;
        } else if (g_strcmp0(ev, "error") == 0) {
            const char *m = json_object_has_member(obj, "message")
                                ? json_object_get_string_member(obj, "message")
                                : "摄像头不可用";
            adw_action_row_set_subtitle(ui->test_row, m);
            stop_test_verify(ui, false);
            return;
        } else if (g_strcmp0(ev, "no_faces_enrolled") == 0 || g_strcmp0(ev, "cancelled") == 0) {
            stop_test_verify(ui, false);
            return;
        }
    }

    test_read_next_line(G_DATA_INPUT_STREAM(src), ui);
}

static void test_read_next_line(GDataInputStream *din, FaceSettingsUI *ui) {
    if (!ui->alive || !ui->test_cancel)
        return;
    g_data_input_stream_read_line_async(din, G_PRIORITY_DEFAULT, ui->test_cancel, test_on_line, ui);
}

static void test_on_connected(GObject *src, GAsyncResult *res, gpointer user_data) {
    FaceSettingsUI *ui = (FaceSettingsUI *)user_data;
    g_autoptr(GError) err = NULL;
    GSocketConnection *conn = g_socket_client_connect_finish(G_SOCKET_CLIENT(src), res, &err);
    if (!ui->alive) {
        if (conn)
            g_object_unref(conn);
        return;
    }
    if (!conn) {
        adw_action_row_set_subtitle(ui->test_row, "无法连接人脸识别服务");
        stop_test_verify(ui, false);
        return;
    }
    ui->test_conn = conn;
    GOutputStream *out = g_io_stream_get_output_stream(G_IO_STREAM(conn));
    const char *req = "{\"cmd\":\"verify\",\"test_mode\":true,\"timeout\":6.0}\n";
    if (!g_output_stream_write_all(out, req, strlen(req), NULL, ui->test_cancel, &err)) {
        adw_action_row_set_subtitle(ui->test_row, "发送测试请求失败");
        stop_test_verify(ui, false);
        return;
    }

    g_autoptr(GDataInputStream) din =
        g_data_input_stream_new(g_io_stream_get_input_stream(G_IO_STREAM(conn)));
    test_read_next_line(din, ui);
}

static void start_test_verify(FaceSettingsUI *ui) {
    if (!ui || !ui->alive || ui->face_count == 0)
        return;
    if (ui->test_conn) {
        stop_test_verify(ui, true);
        adw_action_row_set_subtitle(ui->test_row, "已取消测试");
        return;
    }

    gtk_button_set_label(GTK_BUTTON(ui->test_btn), "停止");
    adw_action_row_set_subtitle(ui->test_row, "正在启动前置摄像头…");

    ui->test_cancel = g_cancellable_new();
    g_autofree char *path = get_socket_path();
    g_autoptr(GSocketClient) client = g_socket_client_new();
    g_autoptr(GSocketAddress) addr = g_unix_socket_address_new(path);
    g_socket_client_connect_async(client, G_SOCKET_CONNECTABLE(addr), ui->test_cancel,
                                  test_on_connected, ui);
}

static void on_test_clicked(GtkWidget *w, gpointer user_data) {
    (void)w;
    start_test_verify((FaceSettingsUI *)user_data);
}

/* ---------- Enrollment dialog flow ---------- */

static void enroll_stop_stream(EnrollDialogCtx *ctx, bool notify_daemon) {
    ctx->active = false;
    if (ctx->cancellable) {
        g_cancellable_cancel(ctx->cancellable);
        g_clear_object(&ctx->cancellable);
    }
    if (ctx->conn) {
        g_io_stream_close(G_IO_STREAM(ctx->conn), NULL, NULL);
        g_clear_object(&ctx->conn);
    }
    if (notify_daemon)
        send_fire_and_forget_cancel();
}

static gboolean enroll_auto_close_cb(gpointer user_data) {
    EnrollDialogCtx *ctx = (EnrollDialogCtx *)user_data;
    if (!ctx->closed && ctx->dialog) {
        adw_dialog_close(ctx->dialog);
    }
    return G_SOURCE_REMOVE;
}

static void enroll_read_next_line(GDataInputStream *din, EnrollDialogCtx *ctx);

static void enroll_on_line(GObject *src, GAsyncResult *res, gpointer user_data) {
    EnrollDialogCtx *ctx = (EnrollDialogCtx *)user_data;
    g_autoptr(GError) err = NULL;
    gsize len = 0;
    g_autofree char *line = g_data_input_stream_read_line_finish_utf8(
        G_DATA_INPUT_STREAM(src), res, &len, &err);

    if (ctx->closed)
        return;

    if (!line) {
        if (!err || !g_error_matches(err, G_IO_ERROR, G_IO_ERROR_CANCELLED)) {
            enroll_stop_stream(ctx, false);
            gtk_widget_set_sensitive(GTK_WIDGET(ctx->start_btn), true);
            gtk_button_set_label(ctx->start_btn, "重新录入");
        }
        return;
    }

    g_autoptr(JsonParser) parser = json_parser_new();
    if (json_parser_load_from_data(parser, line, (gssize)len, NULL)) {
        JsonNode *node = json_parser_get_root(parser);
        JsonObject *obj = (node && JSON_NODE_HOLDS_OBJECT(node)) ? json_node_get_object(node) : NULL;
        const char *ev = (obj && json_object_has_member(obj, "event"))
                             ? json_object_get_string_member(obj, "event")
                             : "";

        if (g_strcmp0(ev, "preview") == 0) {
            if (json_object_has_member(obj, "jpeg_b64")) {
                const char *b64 = json_object_get_string_member(obj, "jpeg_b64");
                if (b64 && b64[0]) {
                    gsize raw_len = 0;
                    guchar *raw = g_base64_decode(b64, &raw_len);
                    if (raw && raw_len > 0) {
                        g_autoptr(GBytes) bytes = g_bytes_new_take(raw, raw_len);
                        g_autoptr(GdkTexture) tex = gdk_texture_new_from_bytes(bytes, NULL);
                        if (tex)
                            gtk_picture_set_paintable(ctx->picture, GDK_PAINTABLE(tex));
                    } else {
                        g_free(raw);
                    }
                }
            }

            gint64 count = json_object_has_member(obj, "count")
                               ? json_object_get_int_member(obj, "count")
                               : 0;
            gint64 target = json_object_has_member(obj, "target")
                                ? json_object_get_int_member(obj, "target")
                                : 5;
            if (target < 1)
                target = 5;
            gtk_progress_bar_set_fraction(ctx->progress, (double)count / (double)target);
            g_autofree char *ptext = g_strdup_printf("已采集 %lld / %lld 张样本",
                                                     (long long)count, (long long)target);
            gtk_progress_bar_set_text(ctx->progress, ptext);

            if (json_object_has_member(obj, "hint")) {
                gtk_label_set_text(ctx->hint_label, json_object_get_string_member(obj, "hint"));
            }
        } else if (g_strcmp0(ev, "enrolled") == 0) {
            gtk_progress_bar_set_fraction(ctx->progress, 1.0);
            gtk_progress_bar_set_text(ctx->progress, "录入完成");
            gtk_label_set_text(ctx->hint_label, "人脸录入成功，现在可以直接刷脸解锁了");
            enroll_stop_stream(ctx, false);
            if (ctx->ui && ctx->ui->alive)
                refresh_state(ctx->ui);
            g_timeout_add(700, enroll_auto_close_cb, ctx);
            return;
        } else if (g_strcmp0(ev, "timeout") == 0 || g_strcmp0(ev, "error") == 0) {
            const char *msg = json_object_has_member(obj, "message")
                                  ? json_object_get_string_member(obj, "message")
                                  : "录入失败，请重试";
            gtk_label_set_text(ctx->hint_label, msg);
            enroll_stop_stream(ctx, false);
            gtk_widget_set_sensitive(GTK_WIDGET(ctx->start_btn), true);
            gtk_button_set_label(ctx->start_btn, "重新录入");
            return;
        } else if (g_strcmp0(ev, "cancelled") == 0) {
            enroll_stop_stream(ctx, false);
            return;
        }
    }

    enroll_read_next_line(G_DATA_INPUT_STREAM(src), ctx);
}

static void enroll_read_next_line(GDataInputStream *din, EnrollDialogCtx *ctx) {
    if (ctx->closed || !ctx->cancellable)
        return;
    g_data_input_stream_read_line_async(din, G_PRIORITY_DEFAULT, ctx->cancellable, enroll_on_line,
                                        ctx);
}

static void enroll_on_connected(GObject *src, GAsyncResult *res, gpointer user_data) {
    EnrollDialogCtx *ctx = (EnrollDialogCtx *)user_data;
    g_autoptr(GError) err = NULL;
    GSocketConnection *conn = g_socket_client_connect_finish(G_SOCKET_CLIENT(src), res, &err);
    if (ctx->closed) {
        if (conn)
            g_object_unref(conn);
        return;
    }
    if (!conn) {
        gtk_label_set_text(ctx->hint_label, "无法连接到人脸识别服务");
        gtk_widget_set_sensitive(GTK_WIDGET(ctx->start_btn), true);
        enroll_stop_stream(ctx, false);
        return;
    }

    ctx->conn = conn;
    const char *name = gtk_editable_get_text(GTK_EDITABLE(ctx->name_row));

    g_autoptr(JsonBuilder) b = json_builder_new();
    json_builder_begin_object(b);
    json_builder_set_member_name(b, "cmd");
    json_builder_add_string_value(b, "enroll");
    json_builder_set_member_name(b, "name");
    json_builder_add_string_value(b, (name && name[0]) ? name : "我的人脸");
    json_builder_set_member_name(b, "samples");
    json_builder_add_int_value(b, 5);
    json_builder_end_object(b);

    g_autoptr(JsonGenerator) gen = json_generator_new();
    g_autoptr(JsonNode) node = json_builder_get_root(b);
    json_generator_set_root(gen, node);
    g_autofree char *raw = json_generator_to_data(gen, NULL);
    g_autofree char *line = g_strconcat(raw, "\n", NULL);

    GOutputStream *out = g_io_stream_get_output_stream(G_IO_STREAM(conn));
    if (!g_output_stream_write_all(out, line, strlen(line), NULL, ctx->cancellable, &err)) {
        gtk_label_set_text(ctx->hint_label, "启动录入失败");
        gtk_widget_set_sensitive(GTK_WIDGET(ctx->start_btn), true);
        enroll_stop_stream(ctx, false);
        return;
    }

    g_autoptr(GDataInputStream) din =
        g_data_input_stream_new(g_io_stream_get_input_stream(G_IO_STREAM(conn)));
    enroll_read_next_line(din, ctx);
}

static void on_enroll_start_clicked(GtkButton *btn, gpointer user_data) {
    (void)btn;
    EnrollDialogCtx *ctx = (EnrollDialogCtx *)user_data;
    if (ctx->closed || ctx->active)
        return;

    ctx->active = true;
    gtk_widget_set_sensitive(GTK_WIDGET(ctx->start_btn), false);
    gtk_progress_bar_set_fraction(ctx->progress, 0.0);
    gtk_progress_bar_set_text(ctx->progress, "正在打开前置摄像头…");
    gtk_label_set_text(ctx->hint_label, "请正视前置摄像头，保持光线充足");

    ctx->cancellable = g_cancellable_new();
    g_autofree char *path = get_socket_path();
    g_autoptr(GSocketClient) client = g_socket_client_new();
    g_autoptr(GSocketAddress) addr = g_unix_socket_address_new(path);
    g_socket_client_connect_async(client, G_SOCKET_CONNECTABLE(addr), ctx->cancellable,
                                  enroll_on_connected, ctx);
}

static void on_enroll_cancel_clicked(GtkButton *btn, gpointer user_data) {
    (void)btn;
    EnrollDialogCtx *ctx = (EnrollDialogCtx *)user_data;
    if (ctx->dialog)
        adw_dialog_close(ctx->dialog);
}

static void on_enroll_dialog_closed(AdwDialog *dlg, gpointer user_data) {
    (void)dlg;
    EnrollDialogCtx *ctx = (EnrollDialogCtx *)user_data;
    ctx->closed = true;
    enroll_stop_stream(ctx, true);
    g_free(ctx);
}

static void open_enroll_dialog(FaceSettingsUI *ui) {
    if (!ui || !ui->alive)
        return;
    stop_test_verify(ui, true);

    EnrollDialogCtx *ctx = g_new0(EnrollDialogCtx, 1);
    ctx->ui = ui;

    AdwDialog *dlg = adw_dialog_new();
    adw_dialog_set_title(dlg, "录入新人脸");
    adw_dialog_set_content_width(dlg, 460);
    ctx->dialog = dlg;

    GtkWidget *toolbar_view = adw_toolbar_view_new();
    GtkWidget *header = adw_header_bar_new();
    adw_toolbar_view_add_top_bar(ADW_TOOLBAR_VIEW(toolbar_view), header);

    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 14);
    gtk_widget_set_margin_top(box, 12);
    gtk_widget_set_margin_bottom(box, 18);
    gtk_widget_set_margin_start(box, 18);
    gtk_widget_set_margin_end(box, 18);

    GtkWidget *frame = gtk_frame_new(NULL);
    gtk_widget_set_halign(frame, GTK_ALIGN_CENTER);
    GtkWidget *pic = gtk_picture_new();
    gtk_widget_set_size_request(pic, 420, 236);
    gtk_picture_set_content_fit(GTK_PICTURE(pic), GTK_CONTENT_FIT_COVER);
    gtk_frame_set_child(GTK_FRAME(frame), pic);
    ctx->picture = GTK_PICTURE(pic);
    gtk_box_append(GTK_BOX(box), frame);

    GtkWidget *hint = gtk_label_new("点击“开始录入”并正视前置摄像头");
    gtk_widget_add_css_class(hint, "heading");
    gtk_label_set_wrap(GTK_LABEL(hint), true);
    gtk_label_set_justify(GTK_LABEL(hint), GTK_JUSTIFY_CENTER);
    ctx->hint_label = GTK_LABEL(hint);
    gtk_box_append(GTK_BOX(box), hint);

    GtkWidget *prog = gtk_progress_bar_new();
    gtk_progress_bar_set_show_text(GTK_PROGRESS_BAR(prog), true);
    gtk_progress_bar_set_text(GTK_PROGRESS_BAR(prog), "准备就绪");
    ctx->progress = GTK_PROGRESS_BAR(prog);
    gtk_box_append(GTK_BOX(box), prog);

    GtkWidget *listbox = gtk_list_box_new();
    gtk_widget_add_css_class(listbox, "boxed-list");
    gtk_list_box_set_selection_mode(GTK_LIST_BOX(listbox), GTK_SELECTION_NONE);
    GtkWidget *name_row = adw_entry_row_new();
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(name_row), "人脸名称");
    g_autofree char *def_name = g_strdup_printf("人脸 %d", ui->face_count + 1);
    gtk_editable_set_text(GTK_EDITABLE(name_row), def_name);
    gtk_list_box_append(GTK_LIST_BOX(listbox), name_row);
    ctx->name_row = ADW_ENTRY_ROW(name_row);
    gtk_box_append(GTK_BOX(box), listbox);

    GtkWidget *btn_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    gtk_widget_set_halign(btn_box, GTK_ALIGN_CENTER);
    gtk_widget_set_margin_top(btn_box, 4);

    GtkWidget *cancel_btn = gtk_button_new_with_label("取消");
    gtk_widget_add_css_class(cancel_btn, "pill");
    ctx->cancel_btn = GTK_BUTTON(cancel_btn);
    g_signal_connect(cancel_btn, "clicked", G_CALLBACK(on_enroll_cancel_clicked), ctx);
    gtk_box_append(GTK_BOX(btn_box), cancel_btn);

    GtkWidget *start_btn = gtk_button_new_with_label("开始录入");
    gtk_widget_add_css_class(start_btn, "suggested-action");
    gtk_widget_add_css_class(start_btn, "pill");
    ctx->start_btn = GTK_BUTTON(start_btn);
    g_signal_connect(start_btn, "clicked", G_CALLBACK(on_enroll_start_clicked), ctx);
    gtk_box_append(GTK_BOX(btn_box), start_btn);

    gtk_box_append(GTK_BOX(box), btn_box);

    adw_toolbar_view_set_content(ADW_TOOLBAR_VIEW(toolbar_view), box);
    adw_dialog_set_child(dlg, toolbar_view);

    g_signal_connect(dlg, "closed", G_CALLBACK(on_enroll_dialog_closed), ctx);
    adw_dialog_present(dlg, ui->screen_page);
}

static void on_enroll_clicked(GtkWidget *w, gpointer user_data) {
    (void)w;
    open_enroll_dialog((FaceSettingsUI *)user_data);
}

/* ---------- Injection into CcScreenPage ---------- */

static void face_ui_destroy(gpointer data) {
    FaceSettingsUI *ui = (FaceSettingsUI *)data;
    if (!ui)
        return;
    ui->alive = false;
    stop_test_verify(ui, true);
    if (ui->face_rows)
        g_ptr_array_unref(ui->face_rows);
    g_free(ui);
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

static void inject_into_screen_page(GtkWidget *page) {
    if (g_object_get_data(G_OBJECT(page), FACE_INJECT_KEY))
        return;

    AdwPreferencesPage *pref_page = find_preferences_page(page);
    if (!pref_page)
        return;

    FaceSettingsUI *ui = g_new0(FaceSettingsUI, 1);
    ui->screen_page = page;
    ui->pref_page = pref_page;
    ui->face_rows = g_ptr_array_new();
    ui->alive = true;
    ui->syncing_ui = true;

    /* Group 1: Main Face Recognition controls */
    AdwPreferencesGroup *grp = ADW_PREFERENCES_GROUP(adw_preferences_group_new());
    adw_preferences_group_set_title(grp, "人脸识别");
    adw_preferences_group_set_description(grp, "正在连接人脸识别服务…");
    ui->main_group = grp;

    /* Lock-screen enabled switch */
    GtkWidget *enabled_row = adw_switch_row_new();
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(enabled_row), "锁屏人脸解锁");
    adw_action_row_set_subtitle(ADW_ACTION_ROW(enabled_row), "锁屏亮屏后自动检测面部并解锁");
    adw_switch_row_set_active(ADW_SWITCH_ROW(enabled_row), true);
    ui->enabled_row = ADW_SWITCH_ROW(enabled_row);
    g_signal_connect(enabled_row, "notify::active", G_CALLBACK(on_switch_notify), ui);
    adw_preferences_group_add(grp, enabled_row);

    /* Direct unlock switch */
    GtkWidget *direct_row = adw_switch_row_new();
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(direct_row), "锁屏识别后直接解锁");
    adw_action_row_set_subtitle(ADW_ACTION_ROW(direct_row),
                                "关闭时识别成功后需点击锁屏提示再进入桌面");
    adw_switch_row_set_active(ADW_SWITCH_ROW(direct_row), true);
    ui->direct_row = ADW_SWITCH_ROW(direct_row);
    g_signal_connect(direct_row, "notify::active", G_CALLBACK(on_switch_notify), ui);
    adw_preferences_group_add(grp, direct_row);

    /* PAM / Polkit authorization switch (independent of lock-screen unlock) */
    GtkWidget *pam_row = adw_switch_row_new();
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(pam_row), "系统授权弹窗人脸识别");
    adw_action_row_set_subtitle(ADW_ACTION_ROW(pam_row),
                                "弹出 GNOME 密码授权框时自动刷脸免输密码（与锁屏解锁独立）");
    adw_switch_row_set_active(ADW_SWITCH_ROW(pam_row), true);
    ui->pam_enabled_row = ADW_SWITCH_ROW(pam_row);
    g_signal_connect(pam_row, "notify::active", G_CALLBACK(on_switch_notify), ui);
    adw_preferences_group_add(grp, pam_row);

    /* Strictness combo row */
    GtkWidget *strict_row = adw_combo_row_new();
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(strict_row), "识别严格度");
    adw_action_row_set_subtitle(ADW_ACTION_ROW(strict_row), "严格度越高安全性越好，暗光下可适当调低");
    const char *const opts[] = {"宽松（更快）", "标准（推荐）", "严格（更安全）", NULL};
    g_autoptr(GtkStringList) model = gtk_string_list_new(opts);
    adw_combo_row_set_model(ADW_COMBO_ROW(strict_row), G_LIST_MODEL(model));
    adw_combo_row_set_selected(ADW_COMBO_ROW(strict_row), 1);
    ui->strictness_row = ADW_COMBO_ROW(strict_row);
    g_signal_connect(strict_row, "notify::selected", G_CALLBACK(on_combo_notify), ui);
    adw_preferences_group_add(grp, strict_row);

    /* Enroll action row */
    GtkWidget *enroll_row = adw_action_row_new();
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(enroll_row), "录入新人脸");
    adw_action_row_set_subtitle(ADW_ACTION_ROW(enroll_row), "通过前置摄像头采集面部特征用于解锁");
    gtk_list_box_row_set_activatable(GTK_LIST_BOX_ROW(enroll_row), true);
    GtkWidget *enroll_btn = gtk_button_new_with_label("添加");
    gtk_widget_set_valign(enroll_btn, GTK_ALIGN_CENTER);
    gtk_widget_add_css_class(enroll_btn, "suggested-action");
    g_signal_connect(enroll_btn, "clicked", G_CALLBACK(on_enroll_clicked), ui);
    g_signal_connect(enroll_row, "activated", G_CALLBACK(on_enroll_clicked), ui);
    adw_action_row_add_suffix(ADW_ACTION_ROW(enroll_row), enroll_btn);
    ui->enroll_row = ADW_ACTION_ROW(enroll_row);
    adw_preferences_group_add(grp, enroll_row);

    /* Test action row */
    GtkWidget *test_row = adw_action_row_new();
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(test_row), "测试人脸识别");
    adw_action_row_set_subtitle(ADW_ACTION_ROW(test_row), "实时验证当前识别速度与匹配分数");
    gtk_list_box_row_set_activatable(GTK_LIST_BOX_ROW(test_row), true);
    GtkWidget *test_btn = gtk_button_new_with_label("测试");
    gtk_widget_set_valign(test_btn, GTK_ALIGN_CENTER);
    g_signal_connect(test_btn, "clicked", G_CALLBACK(on_test_clicked), ui);
    g_signal_connect(test_row, "activated", G_CALLBACK(on_test_clicked), ui);
    adw_action_row_add_suffix(ADW_ACTION_ROW(test_row), test_btn);
    ui->test_row = ADW_ACTION_ROW(test_row);
    ui->test_btn = test_btn;
    gtk_widget_set_sensitive(test_row, false);
    adw_preferences_group_add(grp, test_row);

    adw_preferences_page_add(pref_page, grp);

    /* Group 2: Enrolled faces list */
    AdwPreferencesGroup *faces_grp = ADW_PREFERENCES_GROUP(adw_preferences_group_new());
    adw_preferences_group_set_title(faces_grp, "已录入的人脸");
    ui->faces_group = faces_grp;
    adw_preferences_page_add(pref_page, faces_grp);

    g_object_set_data_full(G_OBJECT(page), FACE_INJECT_KEY, ui, face_ui_destroy);
    ui->syncing_ui = false;

    refresh_state(ui);
}

static void walk_widget_tree(GtkWidget *w) {
    if (!w)
        return;
    const char *tname = G_OBJECT_TYPE_NAME(w);
    if (tname && g_strcmp0(tname, "CcScreenPage") == 0) {
        inject_into_screen_page(w);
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
