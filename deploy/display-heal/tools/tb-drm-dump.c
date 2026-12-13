/* TB710FU: dump failing DRM atomic commits from gnome-shell (2026-11-19).
 *
 * The greeter/session start hits
 *   [drm:drm_atomic_check_only] [CRTC:253:crtc-0] requires full modeset
 * -> drmModeAtomicCommit returns EINVAL and GNOME drops the frame.  The kernel
 * log does not say *what* in the commit needed the modeset, so this preload
 * prints the rejected request (flags + every object/property/value) to stderr.
 *
 * Loaded with LD_PRELOAD; only acts when comm == gnome-shell.
 */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

/* include/uapi/drm/drm_mode.h */
struct drm_mode_atomic_local {
    uint32_t flags;
    uint32_t count_objs;
    uint64_t objs_ptr;
    uint64_t count_props_ptr;
    uint64_t props_ptr;
    uint64_t prop_values_ptr;
    uint64_t reserved;
    uint64_t user_data;
};

#define DRM_IOCTL_MODE_ATOMIC \
    _IOWR('d', 0xBC, struct drm_mode_atomic_local)

#define DRM_MODE_ATOMIC_TEST_ONLY     (1u << 8)
#define DRM_MODE_ATOMIC_NONBLOCK      (1u << 9)
#define DRM_MODE_ATOMIC_ALLOW_MODESET (1u << 10)
#define DRM_MODE_PAGE_FLIP_EVENT      (1u << 0)
#define DRM_MODE_PAGE_FLIP_ASYNC      (1u << 1)

static int (*real_ioctl)(int, unsigned long, ...) = NULL;

static int
is_shell (void)
{
    static int cached = -1;
    char comm[64] = { 0 };
    FILE *f;
    size_t n;

    if (cached >= 0)
        return cached;

    f = fopen("/proc/self/comm", "r");
    if (!f) {
        cached = 0;
        return cached;
    }
    n = fread(comm, 1, sizeof(comm) - 1, f);
    fclose(f);
    if (n > 0 && comm[n - 1] == '\n')
        comm[n - 1] = '\0';
    cached = (strcmp(comm, "gnome-shell") == 0);
    return cached;
}

static const char *
flags_to_str (uint32_t flags, char *buf, size_t len)
{
    snprintf(buf, len, "0x%x%s%s%s%s%s", flags,
             (flags & DRM_MODE_ATOMIC_ALLOW_MODESET) ? " ALLOW_MODESET" : "",
             (flags & DRM_MODE_ATOMIC_NONBLOCK) ? " NONBLOCK" : "",
             (flags & DRM_MODE_ATOMIC_TEST_ONLY) ? " TEST_ONLY" : "",
             (flags & DRM_MODE_PAGE_FLIP_EVENT) ? " FLIP_EVENT" : "",
             (flags & DRM_MODE_PAGE_FLIP_ASYNC) ? " FLIP_ASYNC" : "");
    return buf;
}

static void
dump_atomic (const struct drm_mode_atomic_local *a)
{
    const uint32_t *objs = (const uint32_t *)(uintptr_t)a->objs_ptr;
    const uint32_t *counts = (const uint32_t *)(uintptr_t)a->count_props_ptr;
    const uint32_t *props = (const uint32_t *)(uintptr_t)a->props_ptr;
    const uint64_t *values = (const uint64_t *)(uintptr_t)a->prop_values_ptr;
    char flagbuf[128];
    unsigned int i, j, p = 0;

    fprintf(stderr, "[drm-dump] ATOMIC FAIL errno=%d (%s) flags=%s objs=%u\n",
            errno, strerror(errno), flags_to_str(a->flags, flagbuf,
                                                 sizeof(flagbuf)),
            a->count_objs);
    for (i = 0; i < a->count_objs && i < 32; i++) {
        fprintf(stderr, "[drm-dump]   obj=%u props=%u:", objs[i], counts[i]);
        for (j = 0; j < counts[i] && p < 256; j++, p++)
            fprintf(stderr, " %u=%llu", props[p],
                    (unsigned long long)values[p]);
        fprintf(stderr, "\n");
    }
    fflush(stderr);
}

int
ioctl (int fd, unsigned long request, ...)
{
    va_list ap;
    void *arg;
    int ret;

    va_start(ap, request);
    arg = va_arg(ap, void *);
    va_end(ap);

    if (!real_ioctl)
        real_ioctl = dlsym(RTLD_NEXT, "ioctl");

    if (request != DRM_IOCTL_MODE_ATOMIC || !is_shell())
        return real_ioctl(fd, request, arg);

    ret = real_ioctl(fd, request, arg);
    if (ret < 0 && errno == EINVAL)
        dump_atomic((const struct drm_mode_atomic_local *)arg);
    return ret;
}
