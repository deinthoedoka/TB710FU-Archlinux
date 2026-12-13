/*
 * pam_tb_face.c - Lightweight PAM authentication module for TB710FU
 *
 * Bridges Linux-PAM (polkit-1, sudo, etc.) to the user's running
 * tb-face-daemon over AF_UNIX (/run/user/<uid>/tb-face-unlock.sock).
 *
 * Designed to work inside polkit-agent-helper@.service's strict systemd
 * sandbox (PrivateDevices=yes, ProtectHome=yes, ProtectSystem=strict,
 * RestrictAddressFamilies=AF_UNIX, NoNewPrivileges=yes).
 */

#define _GNU_SOURCE

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pwd.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/un.h>
#include <syslog.h>
#include <time.h>
#include <unistd.h>

#define PAM_SM_AUTH
#include <security/pam_ext.h>
#include <security/pam_modules.h>

#define DEFAULT_TIMEOUT_SEC 4.0
#define MIN_TIMEOUT_SEC     1.0
#define MAX_TIMEOUT_SEC     15.0
#define CONNECT_TIMEOUT_MS  500
#define LINE_BUF_SIZE       2048

struct cfg {
    double timeout_sec;
    bool quiet;
    bool debug;
    const char *service_override;
};

static double mono_now(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0)
        return 0.0;
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

static void parse_args(int argc, const char **argv, struct cfg *c) {
    c->timeout_sec = DEFAULT_TIMEOUT_SEC;
    c->quiet = false;
    c->debug = false;
    c->service_override = NULL;

    for (int i = 0; i < argc; i++) {
        if (!argv[i])
            continue;
        if (strcmp(argv[i], "quiet") == 0) {
            c->quiet = true;
        } else if (strcmp(argv[i], "debug") == 0) {
            c->debug = true;
        } else if (strncmp(argv[i], "timeout=", 8) == 0) {
            char *end = NULL;
            double v = strtod(argv[i] + 8, &end);
            if (end && *end == '\0' && v >= MIN_TIMEOUT_SEC && v <= MAX_TIMEOUT_SEC)
                c->timeout_sec = v;
        } else if (strncmp(argv[i], "service=", 8) == 0 && argv[i][8] != '\0') {
            c->service_override = argv[i] + 8;
        }
    }
}

static bool is_remote_session(pam_handle_t *pamh) {
    const void *rhost_v = NULL;
    if (pam_get_item(pamh, PAM_RHOST, &rhost_v) == PAM_SUCCESS && rhost_v) {
        const char *rhost = (const char *)rhost_v;
        if (rhost[0] != '\0' &&
            strcmp(rhost, "localhost") != 0 &&
            strcmp(rhost, "127.0.0.1") != 0 &&
            strcmp(rhost, "::1") != 0) {
            return true;
        }
    }
    const char *ssh_conn = getenv("SSH_CONNECTION");
    if (ssh_conn && ssh_conn[0] != '\0')
        return true;
    const char *ssh_tty = getenv("SSH_TTY");
    if (ssh_tty && ssh_tty[0] != '\0')
        return true;
    return false;
}

static int connect_unix_timeout(const char *path, int timeout_ms) {
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0)
        return -1;

    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    size_t path_len = strlen(path);
    if (path_len >= sizeof(addr.sun_path)) {
        close(fd);
        errno = ENAMETOOLONG;
        return -1;
    }
    memcpy(addr.sun_path, path, path_len + 1);

    int rc = connect(fd, (struct sockaddr *)&addr, sizeof(addr));
    if (rc < 0) {
        if (errno != EINPROGRESS) {
            close(fd);
            return -1;
        }
        struct pollfd pfd = { .fd = fd, .events = POLLOUT };
        int prc = poll(&pfd, 1, timeout_ms);
        if (prc <= 0) {
            close(fd);
            errno = (prc == 0) ? ETIMEDOUT : errno;
            return -1;
        }
        int so_err = 0;
        socklen_t len = sizeof(so_err);
        if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &so_err, &len) < 0 || so_err != 0) {
            close(fd);
            errno = so_err ? so_err : ECONNREFUSED;
            return -1;
        }
    }
    return fd;
}

static bool write_all_timeout(int fd, const char *buf, size_t len, int timeout_ms) {
    size_t off = 0;
    double deadline = mono_now() + (double)timeout_ms / 1000.0;
    while (off < len) {
        ssize_t n = send(fd, buf + off, len - off, MSG_NOSIGNAL);
        if (n > 0) {
            off += (size_t)n;
            continue;
        }
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            int rem_ms = (int)((deadline - mono_now()) * 1000.0);
            if (rem_ms <= 0)
                return false;
            struct pollfd pfd = { .fd = fd, .events = POLLOUT };
            if (poll(&pfd, 1, rem_ms) <= 0)
                return false;
            continue;
        }
        return false;
    }
    return true;
}

/* Extract JSON string value for a simple flat key like "event": "matched" */
static bool json_get_string(const char *json, const char *key, char *out, size_t out_sz) {
    char pat[64];
    int n = snprintf(pat, sizeof(pat), "\"%s\"", key);
    if (n <= 0 || (size_t)n >= sizeof(pat))
        return false;

    const char *p = strstr(json, pat);
    if (!p)
        return false;
    p += n;
    while (*p == ' ' || *p == '\t')
        p++;
    if (*p != ':')
        return false;
    p++;
    while (*p == ' ' || *p == '\t')
        p++;
    if (*p != '"')
        return false;
    p++;

    size_t i = 0;
    while (*p && *p != '"' && i + 1 < out_sz) {
        if (*p == '\\' && p[1]) {
            p++;
        }
        out[i++] = *p++;
    }
    out[i] = '\0';
    return (*p == '"');
}

static void send_pam_msg(pam_handle_t *pamh, int style, const char *msg) {
    if (!msg || !msg[0])
        return;
    if (style == PAM_ERROR_MSG)
        pam_error(pamh, "%s", msg);
    else
        pam_info(pamh, "%s", msg);
}

static void sanitize_json_token(const char *src, char *dst, size_t dst_sz) {
    size_t i = 0;
    if (!src) {
        dst[0] = '\0';
        return;
    }
    for (; *src && i + 1 < dst_sz; src++) {
        unsigned char ch = (unsigned char)*src;
        if ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
            (ch >= '0' && ch <= '9') || ch == '-' || ch == '_' || ch == '.') {
            dst[i++] = (char)ch;
        }
    }
    dst[i] = '\0';
}

PAM_EXTERN int pam_sm_authenticate(pam_handle_t *pamh, int flags,
                                   int argc, const char **argv) {
    struct cfg c;
    parse_args(argc, argv, &c);
    if (flags & PAM_SILENT)
        c.quiet = true;

    const char *user = NULL;
    if (pam_get_user(pamh, &user, NULL) != PAM_SUCCESS || !user || !user[0]) {
        return PAM_IGNORE;
    }

    if (is_remote_session(pamh)) {
        if (c.debug)
            pam_syslog(pamh, LOG_DEBUG, "skipping face auth for remote session (user=%s)", user);
        return PAM_IGNORE;
    }

    struct passwd pwd;
    struct passwd *pwd_res = NULL;
    char pwbuf[4096];
    if (getpwnam_r(user, &pwd, pwbuf, sizeof(pwbuf), &pwd_res) != 0 || !pwd_res) {
        return PAM_IGNORE;
    }
    if (pwd.pw_uid == 0) {
        return PAM_IGNORE;
    }

    char sock_paths[2][108];
    snprintf(sock_paths[0], sizeof(sock_paths[0]),
             "/run/tb-face-unlock/uid-%u/face.sock", (unsigned int)pwd.pw_uid);
    snprintf(sock_paths[1], sizeof(sock_paths[1]),
             "/run/user/%u/tb-face-unlock.sock", (unsigned int)pwd.pw_uid);

    int fd = -1;
    for (int i = 0; i < 2; i++) {
        fd = connect_unix_timeout(sock_paths[i], CONNECT_TIMEOUT_MS);
        if (fd >= 0)
            break;
        if (c.debug)
            pam_syslog(pamh, LOG_DEBUG, "cannot connect %s: %s", sock_paths[i], strerror(errno));
    }
    if (fd < 0) {
        return PAM_IGNORE;
    }

    const void *svc_v = NULL;
    const char *svc_raw = c.service_override;
    if (!svc_raw && pam_get_item(pamh, PAM_SERVICE, &svc_v) == PAM_SUCCESS && svc_v) {
        svc_raw = (const char *)svc_v;
    }
    char svc_clean[64];
    sanitize_json_token(svc_raw ? svc_raw : "unknown", svc_clean, sizeof(svc_clean));

    char req[256];
    int rn = snprintf(req, sizeof(req),
                      "{\"cmd\":\"verify\",\"skip_delay\":true,\"timeout\":%.2f,"
                      "\"source\":\"pam\",\"pam_service\":\"%s\"}\n",
                      c.timeout_sec, svc_clean);
    if (rn <= 0 || (size_t)rn >= sizeof(req) ||
        !write_all_timeout(fd, req, (size_t)rn, 500)) {
        close(fd);
        return PAM_IGNORE;
    }

    char buf[LINE_BUF_SIZE];
    size_t used = 0;
    double deadline = mono_now() + c.timeout_sec + 3.0;
    bool showed_scanning = false;
    int result = PAM_IGNORE;

    for (;;) {
        double rem = deadline - mono_now();
        if (rem <= 0.0) {
            if (showed_scanning && !c.quiet)
                send_pam_msg(pamh, PAM_TEXT_INFO, "人脸识别超时，请输入密码");
            break;
        }

        int wait_ms = (int)(rem * 1000.0);
        if (wait_ms > 500)
            wait_ms = 500;
        if (wait_ms < 20)
            wait_ms = 20;

        struct pollfd pfd = { .fd = fd, .events = POLLIN };
        int prc = poll(&pfd, 1, wait_ms);
        if (prc == 0)
            continue;
        if (prc < 0) {
            if (errno == EINTR)
                break;
            break;
        }

        if (used + 1 >= sizeof(buf)) {
            /* Line too long; reset buffer safely */
            used = 0;
        }
        ssize_t n = recv(fd, buf + used, sizeof(buf) - 1 - used, 0);
        if (n <= 0) {
            if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
                continue;
            break;
        }
        used += (size_t)n;
        buf[used] = '\0';

        char *nl = NULL;
        while ((nl = strchr(buf, '\n')) != NULL) {
            *nl = '\0';
            char ev[64] = {0};
            if (json_get_string(buf, "event", ev, sizeof(ev))) {
                if (c.debug)
                    pam_syslog(pamh, LOG_DEBUG, "event=%s user=%s svc=%s", ev, user, svc_clean);

                if (strcmp(ev, "scanning") == 0) {
                    if (!showed_scanning && !c.quiet) {
                        send_pam_msg(pamh, PAM_TEXT_INFO, "正在进行人脸识别…");
                        showed_scanning = true;
                    }
                } else if (strcmp(ev, "matched") == 0) {
                    pam_syslog(pamh, LOG_INFO,
                               "face authentication succeeded for user=%s service=%s",
                               user, svc_clean);
                    if (!c.quiet)
                        send_pam_msg(pamh, PAM_TEXT_INFO, "人脸识别已通过");
                    result = PAM_SUCCESS;
                    goto done;
                } else if (strcmp(ev, "timeout") == 0) {
                    pam_syslog(pamh, LOG_INFO,
                               "face authentication timeout for user=%s service=%s",
                               user, svc_clean);
                    if (!c.quiet)
                        send_pam_msg(pamh, PAM_TEXT_INFO, "未识别到人脸，请输入密码");
                    result = PAM_IGNORE;
                    goto done;
                } else if (strcmp(ev, "disabled") == 0 ||
                           strcmp(ev, "pam_disabled") == 0 ||
                           strcmp(ev, "no_faces_enrolled") == 0 ||
                           strcmp(ev, "cancelled") == 0 ||
                           strcmp(ev, "error") == 0) {
                    if (strcmp(ev, "error") == 0) {
                        pam_syslog(pamh, LOG_WARNING,
                                   "face daemon error for user=%s service=%s",
                                   user, svc_clean);
                    }
                    result = PAM_IGNORE;
                    goto done;
                }
            }

            size_t consumed = (size_t)(nl - buf) + 1;
            size_t left = used - consumed;
            if (left > 0)
                memmove(buf, nl + 1, left);
            used = left;
            buf[used] = '\0';
        }
    }

done:
    close(fd);
    return result;
}

PAM_EXTERN int pam_sm_setcred(pam_handle_t *pamh, int flags,
                              int argc, const char **argv) {
    (void)pamh;
    (void)flags;
    (void)argc;
    (void)argv;
    return PAM_SUCCESS;
}
