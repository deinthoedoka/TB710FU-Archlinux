/* TB710FU: trace Clutter frame clock activity inside gnome-shell.
 *
 * Purpose (2026-11-19): at session start the compositor sometimes scans out
 * black frames and then stops submitting commits at all (`total_framecount`
 * freezes) until a full modeset.  This preload logs, for the first 60 s of the
 * shell process, every frame clock schedule/dispatch/present/inhibit call so
 * we can tell *where* the clock stops (no update scheduled vs. no presented
 * event delivered vs. dispatch error).
 *
 * Only acts when comm == gnome-shell.  Output goes to stderr -> journal.
 */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static double g_start;
static int g_shell = -1;

static double
now_sec (void)
{
    struct timespec ts;
    clock_gettime (CLOCK_MONOTONIC, &ts);
    return (double) ts.tv_sec + (double) ts.tv_nsec / 1e9;
}

static int
is_shell (void)
{
    char comm[64] = { 0 };
    FILE *f;
    size_t n;

    if (g_shell >= 0)
        return g_shell;
    f = fopen("/proc/self/comm", "r");
    if (!f)
        return (g_shell = 0);
    n = fread(comm, 1, sizeof(comm) - 1, f);
    fclose(f);
    if (n > 0 && comm[n - 1] == '\n')
        comm[n - 1] = '\0';
    g_shell = (strcmp(comm, "gnome-shell") == 0);
    return g_shell;
}

#define LOG(...)                                                  \
    do {                                                          \
        if (!is_shell ())                                         \
            break;                                                \
        if (now_sec () - g_start > 60.0)                          \
            break;                                                \
        fprintf (stderr, "[frame] %6.3f ", now_sec () - g_start); \
        fprintf (stderr, __VA_ARGS__);                            \
        fputc ('\n', stderr);                                     \
        fflush (stderr);                                          \
    } while (0)

__attribute__((constructor)) static void
init (void)
{
    g_start = now_sec ();
}

void
clutter_frame_clock_schedule_update (void *clock)
{
    static void (*real) (void *);
    LOG ("schedule_update        clock=%p", clock);
    if (!real)
        real = dlsym (RTLD_NEXT, "clutter_frame_clock_schedule_update");
    real (clock);
}

void
clutter_frame_clock_schedule_update_now (void *clock)
{
    static void (*real) (void *);
    LOG ("schedule_update_now    clock=%p", clock);
    if (!real)
        real = dlsym (RTLD_NEXT, "clutter_frame_clock_schedule_update_now");
    real (clock);
}

void
clutter_frame_clock_notify_presented (void *clock, void *frame_info)
{
    static void (*real) (void *, void *);
    LOG ("notify_presented       clock=%p", clock);
    if (!real)
        real = dlsym (RTLD_NEXT, "clutter_frame_clock_notify_presented");
    real (clock, frame_info);
}

void
clutter_frame_clock_notify_ready (void *clock)
{
    static void (*real) (void *);
    LOG ("notify_ready           clock=%p", clock);
    if (!real)
        real = dlsym (RTLD_NEXT, "clutter_frame_clock_notify_ready");
    real (clock);
}

int
clutter_frame_clock_dispatch (void *clock, int64_t time_us)
{
    static int (*real) (void *, int64_t);
    int ret;

    if (!real)
        real = dlsym (RTLD_NEXT, "clutter_frame_clock_dispatch");
    ret = real (clock, time_us);
    LOG ("dispatch               clock=%p ret=%d", clock, ret);
    return ret;
}

void
clutter_frame_clock_inhibit (void *clock)
{
    static void (*real) (void *);
    LOG ("inhibit                clock=%p", clock);
    if (!real)
        real = dlsym (RTLD_NEXT, "clutter_frame_clock_inhibit");
    real (clock);
}

void
clutter_frame_clock_uninhibit (void *clock)
{
    static void (*real) (void *);
    LOG ("uninhibit              clock=%p", clock);
    if (!real)
        real = dlsym (RTLD_NEXT, "clutter_frame_clock_uninhibit");
    real (clock);
}
