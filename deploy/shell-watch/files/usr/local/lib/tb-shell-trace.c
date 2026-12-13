// TB710FU: gnome-shell 页面操作探针（LD_PRELOAD）
//
// 背景：2026-11-19 12:29:26 gnome-shell 收到 SIGSEGV。core 显示 libshell-51.so
// 的可写段（.data/.data.rel.ro，4 页、240 条 R_AARCH64_RELATIVE）在进程里退回了
// “没做过动态重定位的原始文件内容”，于是 GLib 主循环调用
// GSourceFuncs.prepare 时跳到链接期偏移 0x28364（= prepare 在库里的偏移）。
//
// 能让一整段私有页退回文件内容的用户态操作只有：
//   madvise(MADV_DONTNEED)   丢掉私有副本，下次访问重新从文件读
//   munmap / mmap(MAP_FIXED) / mremap  把映射整个换掉
// 内核侧无 swap、无回收（pswpin/pswpout/pgscan 全 0），所以先按用户态嫌疑取证。
//
// 本探针只做一件事：把 gnome-shell 自己发的这几个调用打到 stderr
// （systemd 会话会进 journal，按 _PID 就能和崩溃对账）。其它进程直通：
// /proc/self/comm 不是 gnome-shell 就置 active=0。
//
// 实现要点：
//  - 一律用 syscall() 走原始系统调用，不 dlsym：避免 dlsym→calloc→mmap 递归；
//  - 不 malloc，缓冲区在栈上，多线程可重入；
//  - 不拦截 mprotect（JIT 的 W^X 切换太频繁），只拦 madvise/munmap/
//    mmap(MAP_FIXED)/mremap，这几个都是低频调用。
#define _GNU_SOURCE
#include <fcntl.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <unistd.h>

#ifndef MAP_FIXED
#define MAP_FIXED 0x10
#endif

static int g_active = -1; /* -1=未判定, 0=不是 shell, 1=探针工作 */

/* 只记录落在共享库映射里的操作。
 * 不加过滤的话，SpiderMonkey 的 GC 每秒十几次 madvise(MADV_DONTNEED)（它自己的
 * JIT chunk）和 JIT 的 mmap(MAP_FIXED) 会把 journal 刷满，而我们要找的是
 * “谁动了 .so 的可写段”。映射表在构造函数里抓一次（库都是启动时映射的）。 */
#define MAX_RANGES 2048
#define MAPS_BUF_SIZE 262144
static uint64_t g_rlo[MAX_RANGES];
static uint64_t g_rhi[MAX_RANGES];
static int g_nranges;
static int g_truncated;
static char g_maps[MAPS_BUF_SIZE];

static unsigned hexval(char c)
{
    if (c >= '0' && c <= '9')
        return (unsigned)(c - '0');
    if (c >= 'a' && c <= 'f')
        return (unsigned)(c - 'a' + 10);
    if (c >= 'A' && c <= 'F')
        return (unsigned)(c - 'A' + 10);
    return 0;
}

static void load_lib_ranges(void)
{
    char *buf = g_maps;
    char *p, *end;
    long n, off = 0;
    /* TB_SHELL_TRACE_MAPS 只给 install.sh 的回归测试用（喂一个大的假 maps） */
    const char *maps_path = getenv("TB_SHELL_TRACE_MAPS");
    int fd;

    if (!maps_path || !*maps_path)
        maps_path = "/proc/self/maps";
    fd = (int)syscall(SYS_openat, AT_FDCWD, maps_path, O_RDONLY, 0);

    if (fd < 0)
        return;
    /* 一次 read() 最多只给 64KB，而 gnome-shell 的 maps 有 160KB+（libshell
     * 在高地址区，位于第 160KB 附近）。之前只读一次，过滤表只剩 30 多条，
     * 对 libshell 的 madvise/munmap 全部被当成“不在库里”丢掉了。 */
    while (off < (long)sizeof(g_maps) - 1) {
        n = syscall(SYS_read, fd, buf + off, sizeof(g_maps) - 1 - (size_t)off);
        if (n <= 0)
            break;
        off += n;
    }
    syscall(SYS_close, fd);
    if (off <= 0)
        return;
    buf[off] = '\0';

    for (p = buf; *p; p = (*end) ? end + 1 : end) {
        uint64_t lo = 0, hi = 0;
        char *q = p;
        int is_so = 0;
        char *r;

        for (end = p; *end && *end != '\n'; end++)
            ;
        while (*q && *q != '-' && q < end) {
            lo = (lo << 4) | hexval(*q);
            q++;
        }
        if (*q != '-')
            continue;
        q++;
        while (*q && *q != ' ' && q < end) {
            hi = (hi << 4) | hexval(*q);
            q++;
        }
        for (r = q; r + 2 < end; r++) {
            if (r[0] == '.' && r[1] == 's' && r[2] == 'o') {
                is_so = 1;
                break;
            }
        }
        if (is_so && hi > lo) {
            if (g_nranges < MAX_RANGES) {
                g_rlo[g_nranges] = lo;
                g_rhi[g_nranges] = hi;
                g_nranges++;
            } else {
                g_truncated = 1;
            }
        }
    }
}

static int hits_lib(uint64_t addr, uint64_t len)
{
    uint64_t end = addr + len;
    int i;

    if (g_nranges == 0)
        return 1; /* 映射表没读到就不过滤，宁多勿漏 */
    for (i = 0; i < g_nranges; i++) {
        if (addr < g_rhi[i] && end > g_rlo[i])
            return 1;
    }
    return 0;
}

static int same(const char *a, const char *b)
{
    while (*a && *a == *b) {
        a++;
        b++;
    }
    return *a == *b;
}

static int is_gnome_shell(void)
{
    char b[64];
    int n;
    int fd = (int)syscall(SYS_openat, AT_FDCWD, "/proc/self/comm", O_RDONLY, 0);

    if (fd < 0)
        return 0;
    n = (int)syscall(SYS_read, fd, b, sizeof(b) - 1);
    syscall(SYS_close, fd);
    if (n <= 0)
        return 0;
    b[n] = '\0';
    while (n > 0 && (b[n - 1] == '\n' || b[n - 1] == ' '))
        b[--n] = '\0';
    return same(b, "gnome-shell");
}

static char *put_str(char *p, const char *s)
{
    while (*s)
        *p++ = *s++;
    return p;
}

static char *put_hex(char *p, uint64_t v)
{
    char t[16];
    int n = 0;

    *p++ = '0';
    *p++ = 'x';
    if (!v) {
        *p++ = '0';
        return p;
    }
    while (v) {
        unsigned d = (unsigned)(v & 0xf);
        t[n++] = (char)(d < 10 ? '0' + d : 'a' + d - 10);
        v >>= 4;
    }
    while (n)
        *p++ = t[--n];
    return p;
}

static char *put_dec(char *p, long v)
{
    char t[24];
    int n = 0;
    unsigned long u;

    if (v < 0) {
        *p++ = '-';
        u = (unsigned long)(-v);
    } else {
        u = (unsigned long)v;
    }
    if (!u) {
        *p++ = '0';
        return p;
    }
    while (u) {
        t[n++] = (char)('0' + (u % 10));
        u /= 10;
    }
    while (n)
        *p++ = t[--n];
    return p;
}

/* what(addr, len, arg, ret) —— arg 为 -1 时不打印；不在共享库映射里的操作直接丢弃 */
static void emit(const char *what, uint64_t addr, uint64_t len, long arg, long ret)
{
    char buf[192];
    char *p = buf;

    if (g_active != 1)
        return;
    if (!hits_lib(addr, len))
        return;

    p = put_str(p, "[shell-trace] ");
    p = put_str(p, what);
    p = put_str(p, "(addr=");
    p = put_hex(p, addr);
    p = put_str(p, ",len=");
    p = put_hex(p, len);
    if (arg >= 0) {
        p = put_str(p, ",arg=");
        p = put_hex(p, (uint64_t)arg);
    }
    p = put_str(p, ") = ");
    p = put_dec(p, ret);
    *p++ = '\n';

    syscall(SYS_write, 2, buf, (size_t)(p - buf));
}

void *mmap(void *addr, size_t len, int prot, int flags, int fd, off_t off)
{
    void *r;

    if (g_active < 0)
        g_active = is_gnome_shell();
    r = (void *)syscall(SYS_mmap, addr, len, prot, flags, fd, off);
    if (flags & MAP_FIXED)
        emit("mmap-FIXED", (uint64_t)(uintptr_t)addr, (uint64_t)len,
             (long)(unsigned)flags, (long)(intptr_t)r);
    return r;
}

int munmap(void *addr, size_t len)
{
    long r;

    if (g_active < 0)
        g_active = is_gnome_shell();
    r = syscall(SYS_munmap, addr, len);
    emit("munmap", (uint64_t)(uintptr_t)addr, (uint64_t)len, -1, r);
    return (int)r;
}

int madvise(void *addr, size_t len, int advice)
{
    long r;

    if (g_active < 0)
        g_active = is_gnome_shell();
    r = syscall(SYS_madvise, addr, len, advice);
    emit("madvise", (uint64_t)(uintptr_t)addr, (uint64_t)len, (long)advice, r);
    return (int)r;
}

void *mremap(void *old, size_t oldlen, size_t newlen, int flags, ...)
{
    void *newaddr = NULL;
    long r;

    if (g_active < 0)
        g_active = is_gnome_shell();
    if (flags & MREMAP_FIXED) {
        va_list ap;

        va_start(ap, flags);
        newaddr = va_arg(ap, void *);
        va_end(ap);
    }
    r = syscall(SYS_mremap, old, oldlen, newlen, flags, newaddr);
    emit("mremap", (uint64_t)(uintptr_t)old, (uint64_t)newlen, (long)flags, r);
    return (void *)r;
}

__attribute__((constructor)) static void tb_shell_trace_init(void)
{
    char buf[96];
    char *p = buf;

    g_active = is_gnome_shell();
    if (g_active != 1)
        return;
    load_lib_ranges();

    p = put_str(p, "[shell-trace] probe loaded pid=");
    p = put_dec(p, (long)getpid());
    p = put_str(p, " lib_ranges=");
    p = put_dec(p, (long)g_nranges);
    if (g_truncated)
        p = put_str(p, " TRUNCATED");
    *p++ = '\n';
    syscall(SYS_write, 2, buf, (size_t)(p - buf));
}
