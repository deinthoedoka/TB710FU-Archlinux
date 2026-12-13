#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <gtk/gtk.h>
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

typedef enum {
    RING_HIDDEN = 0,
    RING_FOCUSING,
    RING_LOCKED,
    RING_FADING
} RingState;

typedef struct {
    GtkWidget *overlay;
    GtkWidget *viewfinder;
    GtkWidget *drawing_area;
    double x;
    double y;
    RingState state;
    gint64 state_start_us;
    guint tick_id;
    guint gen;
} AfOverlayCtx;

typedef struct {
    AfOverlayCtx *ctx;
    guint gen;
    double nx;
    double ny;
    char reply[64];
} AfFocusReq;

static gboolean on_tick(gpointer user_data) {
    AfOverlayCtx *ctx = (AfOverlayCtx *)user_data;
    if (!ctx || !ctx->drawing_area || !GTK_IS_WIDGET(ctx->drawing_area)) {
        if (ctx) ctx->tick_id = 0;
        return G_SOURCE_REMOVE;
    }

    gint64 now = g_get_monotonic_time();
    double elapsed = (now - ctx->state_start_us) / 1000000.0;

    if (ctx->state == RING_LOCKED && elapsed > 0.45) {
        ctx->state = RING_FADING;
        ctx->state_start_us = now;
    } else if (ctx->state == RING_FADING && elapsed > 0.25) {
        ctx->state = RING_HIDDEN;
        gtk_widget_queue_draw(ctx->drawing_area);
        ctx->tick_id = 0;
        return G_SOURCE_REMOVE;
    } else if (ctx->state == RING_FOCUSING && elapsed > 4.0) {
        ctx->state = RING_HIDDEN;
        gtk_widget_queue_draw(ctx->drawing_area);
        ctx->tick_id = 0;
        return G_SOURCE_REMOVE;
    }

    gtk_widget_queue_draw(ctx->drawing_area);
    return G_SOURCE_CONTINUE;
}

static void start_anim_timer(AfOverlayCtx *ctx) {
    if (ctx->tick_id == 0) {
        ctx->tick_id = g_timeout_add(16, on_tick, ctx);
    }
}

static gboolean on_focus_reply_main(gpointer user_data) {
    AfFocusReq *req = (AfFocusReq *)user_data;
    AfOverlayCtx *ctx = req->ctx;

    if (ctx && ctx->gen == req->gen && GTK_IS_WIDGET(ctx->drawing_area)) {
        if (strncmp(req->reply, "LOCKED", 6) == 0) {
            ctx->state = RING_LOCKED;
            ctx->state_start_us = g_get_monotonic_time();
            start_anim_timer(ctx);
            gtk_widget_queue_draw(ctx->drawing_area);
        } else if (strncmp(req->reply, "UNSUPPORTED", 11) == 0 ||
                   strncmp(req->reply, "ERROR", 5) == 0) {
            ctx->state = RING_HIDDEN;
            gtk_widget_queue_draw(ctx->drawing_area);
        }
    }

    free(req);
    return G_SOURCE_REMOVE;
}

static void *focus_worker_thread(void *arg) {
    AfFocusReq *req = (AfFocusReq *)arg;
    snprintf(req->reply, sizeof(req->reply), "ERROR");

    const char *runtime_dir = getenv("XDG_RUNTIME_DIR");
    if (!runtime_dir || !*runtime_dir) {
        runtime_dir = "/run/user/1000";
    }

    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd >= 0) {
        struct timeval tv;
        tv.tv_sec = 4;
        tv.tv_usec = 0;
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

        struct sockaddr_un addr;
        memset(&addr, 0, sizeof(addr));
        addr.sun_family = AF_UNIX;
        snprintf(addr.sun_path, sizeof(addr.sun_path), "%s/tb-camera-af.sock", runtime_dir);

        if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) == 0) {
            char cmd[64];
            int len = snprintf(cmd, sizeof(cmd), "FOCUS %.4f %.4f\n", req->nx, req->ny);
            if (write(fd, cmd, (size_t)len) == len) {
                ssize_t n = read(fd, req->reply, sizeof(req->reply) - 1);
                if (n > 0) {
                    req->reply[n] = '\0';
                }
            }
        }
        close(fd);
    }

    g_idle_add(on_focus_reply_main, req);
    return NULL;
}

static void on_draw_ring(GtkDrawingArea *area, cairo_t *cr, int width, int height, gpointer user_data) {
    (void)area;
    (void)width;
    (void)height;
    AfOverlayCtx *ctx = (AfOverlayCtx *)user_data;
    if (!ctx || ctx->state == RING_HIDDEN) return;

    gint64 now = g_get_monotonic_time();
    double elapsed = (now - ctx->state_start_us) / 1000000.0;

    double radius = 34.0;
    double alpha = 0.92;
    double r = 1.0, g = 1.0, b = 1.0;

    if (ctx->state == RING_FOCUSING) {
        double t = elapsed < 0.16 ? (elapsed / 0.16) : 1.0;
        double ease = 1.0 - (1.0 - t) * (1.0 - t);
        double scale = 1.38 - 0.38 * ease;
        double pulse = 1.0 + 0.04 * sin(elapsed * 14.0);
        radius = 34.0 * scale * pulse;
        alpha = 0.90;
        r = 1.0; g = 0.96; b = 0.85;
    } else if (ctx->state == RING_LOCKED) {
        radius = 32.0;
        alpha = 0.95;
        r = 0.30; g = 0.88; b = 0.50;
    } else if (ctx->state == RING_FADING) {
        double t = elapsed / 0.25;
        if (t > 1.0) t = 1.0;
        radius = 32.0;
        alpha = 0.95 * (1.0 - t);
        r = 0.30; g = 0.88; b = 0.50;
    }

    cairo_save(cr);
    cairo_set_line_width(cr, 4.0);
    cairo_set_source_rgba(cr, 0.0, 0.0, 0.0, alpha * 0.38);
    cairo_arc(cr, ctx->x, ctx->y, radius, 0, 2.0 * M_PI);
    cairo_stroke(cr);

    cairo_set_line_width(cr, 2.2);
    cairo_set_source_rgba(cr, r, g, b, alpha);
    cairo_arc(cr, ctx->x, ctx->y, radius, 0, 2.0 * M_PI);
    cairo_stroke(cr);

    double tick = 6.0;
    cairo_move_to(cr, ctx->x - radius, ctx->y);
    cairo_line_to(cr, ctx->x - radius + tick, ctx->y);
    cairo_move_to(cr, ctx->x + radius - tick, ctx->y);
    cairo_line_to(cr, ctx->x + radius, ctx->y);
    cairo_move_to(cr, ctx->x, ctx->y - radius);
    cairo_line_to(cr, ctx->x, ctx->y - radius + tick);
    cairo_move_to(cr, ctx->x, ctx->y + radius - tick);
    cairo_line_to(cr, ctx->x, ctx->y + radius);
    cairo_stroke(cr);
    cairo_restore(cr);
}

static gboolean is_interactive_control(GtkWidget *w, GtkWidget *stop_at) {
    for (GtkWidget *cur = w; cur != NULL && cur != stop_at; cur = gtk_widget_get_parent(cur)) {
        if (GTK_IS_BUTTON(cur) ||
            GTK_IS_MENU_BUTTON(cur) ||
            GTK_IS_POPOVER(cur) ||
            GTK_IS_WINDOW_CONTROLS(cur) ||
            GTK_IS_SWITCH(cur) ||
            GTK_IS_SCALE(cur)) {
            return TRUE;
        }
        const char *tname = G_OBJECT_TYPE_NAME(cur);
        if (tname && (strstr(tname, "Button") ||
                      strstr(tname, "Toggle") ||
                      strstr(tname, "Popover") ||
                      strstr(tname, "CameraControls") ||
                      strstr(tname, "HeaderBar"))) {
            return TRUE;
        }
    }
    return FALSE;
}

static void on_overlay_pressed(GtkGestureClick *gesture, int n_press, double x, double y, gpointer user_data) {
    (void)gesture;
    (void)n_press;
    AfOverlayCtx *ctx = (AfOverlayCtx *)user_data;
    if (!ctx || !GTK_IS_WIDGET(ctx->overlay) || !GTK_IS_WIDGET(ctx->viewfinder) || !GTK_IS_WIDGET(ctx->drawing_area)) {
        return;
    }

    GtkWidget *picked = gtk_widget_pick(ctx->overlay, x, y, GTK_PICK_DEFAULT);
    if (picked && is_interactive_control(picked, ctx->overlay)) {
        return;
    }

    int vw = gtk_widget_get_width(ctx->viewfinder);
    int vh = gtk_widget_get_height(ctx->viewfinder);
    if (vw <= 10 || vh <= 10) return;

    graphene_point_t src = GRAPHENE_POINT_INIT((float)x, (float)y);
    graphene_point_t vf_pt = GRAPHENE_POINT_INIT((float)x, (float)y);
    if (!gtk_widget_compute_point(ctx->overlay, ctx->viewfinder, &src, &vf_pt)) {
        return;
    }
    if (vf_pt.x < 0.0f || vf_pt.y < 0.0f || vf_pt.x > (float)vw || vf_pt.y > (float)vh) {
        return;
    }

    double nx = vf_pt.x / (double)vw;
    double ny = vf_pt.y / (double)vh;

    graphene_point_t da_pt = GRAPHENE_POINT_INIT((float)x, (float)y);
    if (!gtk_widget_compute_point(ctx->overlay, ctx->drawing_area, &src, &da_pt)) {
        da_pt = src;
    }

    ctx->x = da_pt.x;
    ctx->y = da_pt.y;
    ctx->gen++;
    ctx->state = RING_FOCUSING;
    ctx->state_start_us = g_get_monotonic_time();
    start_anim_timer(ctx);
    gtk_widget_queue_draw(ctx->drawing_area);

    fprintf(stderr, "[tb-snapshot-af] tap (%.3f, %.3f) picked=%s\n",
            nx, ny, picked ? G_OBJECT_TYPE_NAME(picked) : "null");

    AfFocusReq *req = calloc(1, sizeof(AfFocusReq));
    if (!req) return;
    req->ctx = ctx;
    req->gen = ctx->gen;
    req->nx = nx;
    req->ny = ny;

    pthread_t tid;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    if (pthread_create(&tid, &attr, focus_worker_thread, req) != 0) {
        free(req);
    }
    pthread_attr_destroy(&attr);
}

static void on_ctx_destroy(gpointer data) {
    AfOverlayCtx *ctx = (AfOverlayCtx *)data;
    if (!ctx) return;
    if (ctx->tick_id != 0) {
        g_source_remove(ctx->tick_id);
        ctx->tick_id = 0;
    }
    free(ctx);
}

static GtkWidget *find_viewfinder(GtkWidget *w) {
    if (!w) return NULL;
    const char *tname = G_OBJECT_TYPE_NAME(w);
    if (tname && strcmp(tname, "ApertureViewfinder") == 0) {
        return w;
    }
    for (GtkWidget *c = gtk_widget_get_first_child(w); c != NULL; c = gtk_widget_get_next_sibling(c)) {
        GtkWidget *found = find_viewfinder(c);
        if (found) return found;
    }
    return NULL;
}

static GtkOverlay *find_ancestor_overlay(GtkWidget *w) {
    for (GtkWidget *p = gtk_widget_get_parent(w); p != NULL; p = gtk_widget_get_parent(p)) {
        if (GTK_IS_OVERLAY(p)) return GTK_OVERLAY(p);
    }
    return NULL;
}

typedef struct {
    GtkWidget *window;
    int attempts;
} AttachSearch;

static gboolean try_attach_viewfinder(gpointer user_data) {
    AttachSearch *s = (AttachSearch *)user_data;
    if (!GTK_IS_WIDGET(s->window)) {
        free(s);
        return G_SOURCE_REMOVE;
    }

    GtkWidget *vf = find_viewfinder(s->window);
    if (vf) {
        if (!g_object_get_data(G_OBJECT(vf), "tb-af-attached")) {
            GtkOverlay *overlay = find_ancestor_overlay(vf);
            if (overlay) {
                AfOverlayCtx *ctx = calloc(1, sizeof(AfOverlayCtx));
                ctx->overlay = GTK_WIDGET(overlay);
                ctx->viewfinder = vf;

                GtkWidget *da = gtk_drawing_area_new();
                gtk_widget_set_can_target(da, FALSE);
                gtk_widget_set_can_focus(da, FALSE);
                gtk_widget_set_hexpand(da, TRUE);
                gtk_widget_set_vexpand(da, TRUE);
                gtk_drawing_area_set_draw_func(GTK_DRAWING_AREA(da), on_draw_ring, ctx, NULL);
                gtk_overlay_add_overlay(overlay, da);
                gtk_overlay_set_measure_overlay(overlay, da, FALSE);
                ctx->drawing_area = da;

                GtkGesture *click = gtk_gesture_click_new();
                gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(click), 0);
                gtk_event_controller_set_propagation_phase(GTK_EVENT_CONTROLLER(click), GTK_PHASE_CAPTURE);
                g_signal_connect(click, "pressed", G_CALLBACK(on_overlay_pressed), ctx);
                gtk_widget_add_controller(GTK_WIDGET(overlay), GTK_EVENT_CONTROLLER(click));

                g_object_set_data_full(G_OBJECT(vf), "tb-af-attached", ctx, on_ctx_destroy);
                fprintf(stderr, "[tb-snapshot-af] attached tap-to-focus to GtkOverlay (CAPTURE) over ApertureViewfinder\n");
            }
        }
        free(s);
        return G_SOURCE_REMOVE;
    }

    if (++s->attempts > 30) {
        free(s);
        return G_SOURCE_REMOVE;
    }
    return G_SOURCE_CONTINUE;
}

void gtk_window_present(GtkWindow *window) {
    static void (*real_present)(GtkWindow *) = NULL;
    if (!real_present) {
        real_present = dlsym(RTLD_NEXT, "gtk_window_present");
    }
    if (real_present) {
        real_present(window);
    }
    if (window && GTK_IS_WIDGET(window) && !g_object_get_data(G_OBJECT(window), "tb-af-win-hooked")) {
        g_object_set_data(G_OBJECT(window), "tb-af-win-hooked", GINT_TO_POINTER(1));
        AttachSearch *s = calloc(1, sizeof(AttachSearch));
        s->window = GTK_WIDGET(window);
        g_timeout_add(200, try_attach_viewfinder, s);
    }
}
