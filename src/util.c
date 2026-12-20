#include "common.h"
#include <stdarg.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>

/* --- logging -------------------------------------------------------- */

static void vlog(FILE *to, const char *prefix, const char *fmt, va_list ap) {
    fprintf(to, "%s", prefix);
    vfprintf(to, fmt, ap);
    fputc('\n', to);
    fflush(to);
}

void log_info(const char *fmt, ...) { va_list ap; va_start(ap, fmt); vlog(stdout, "[*] ", fmt, ap); va_end(ap); }
void log_ok  (const char *fmt, ...) { va_list ap; va_start(ap, fmt); vlog(stdout, "[+] ", fmt, ap); va_end(ap); }
void log_warn(const char *fmt, ...) { va_list ap; va_start(ap, fmt); vlog(stderr, "[!] ", fmt, ap); va_end(ap); }
void log_err (const char *fmt, ...) { va_list ap; va_start(ap, fmt); vlog(stderr, "[-] ", fmt, ap); va_end(ap); }

/* --- running commands ------------------------------------------------ */

#define CMD_MAX 4096

static int run_system(const char *cmd) {
    int rc = system(cmd);
    if (rc == -1) return -1;
    if (WIFEXITED(rc))   return WEXITSTATUS(rc);
    if (WIFSIGNALED(rc)) return 128 + WTERMSIG(rc);
    return -1;
}

int run_cmd(const char *fmt, ...) {
    char cmd[CMD_MAX];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(cmd, sizeof(cmd), fmt, ap);
    va_end(ap);
    if (n < 0 || (size_t)n >= sizeof(cmd)) {
        log_err("internal error: command too long, refusing to run a truncated command");
        return -1;
    }
    return run_system(cmd);
}

int run_cmd_silent(const char *fmt, ...) {
    char cmd[CMD_MAX];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(cmd, sizeof(cmd) - 32, fmt, ap);
    va_end(ap);
    if (n < 0 || (size_t)n >= sizeof(cmd) - 32) {
        log_err("internal error: command too long, refusing to run a truncated command");
        return -1;
    }
    strcat(cmd, " > /dev/null 2>&1");
    return run_system(cmd);
}

int shell_quote(const char *in, char *out, size_t outlen) {
    size_t o = 0;
    if (outlen < 3) return -1;
    out[o++] = '\'';
    for (const char *p = in; *p; p++) {
        if (*p == '\'') {
            if (o + 4 >= outlen) return -1;
            out[o++] = '\''; out[o++] = '\\'; out[o++] = '\''; out[o++] = '\'';
        } else {
            if (o + 1 >= outlen) return -1;
            out[o++] = *p;
        }
    }
    if (o + 2 > outlen) return -1;
    out[o++] = '\'';
    out[o] = '\0';
    return 0;
}

/* --- filesystem / privileges ---------------------------------------- */

int ensure_dir(const char *path) {
    char tmp[512];
    size_t len = strlen(path);
    if (len == 0 || len >= sizeof(tmp)) return 1;
    memcpy(tmp, path, len + 1);
    if (len > 1 && tmp[len - 1] == '/') tmp[len - 1] = '\0';

    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            if (mkdir(tmp, 0755) != 0 && errno != EEXIST) return 1;
            *p = '/';
        }
    }
    if (mkdir(tmp, 0755) != 0 && errno != EEXIST) return 1;
    return 0;
}

void require_root(const char *argv0) {
    if (geteuid() != 0) {
        log_err("This operation needs root privileges.");
        log_err("Please run again using: sudo %s ...", argv0);
        exit(1);
    }
}

void chomp(char *s) {
    size_t n = strlen(s);
    while (n > 0 && (s[n - 1] == '\n' || s[n - 1] == '\r')) s[--n] = '\0';
}

/* --- randomness ------------------------------------------------------ */

int util_random_string(char *out, size_t len, const char *charset) {
    size_t n = strlen(charset);
    if (n == 0 || n > 255) return -1;
    int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;

    /* rejection sampling so every character is equally likely */
    unsigned limit = 256 - (256 % (unsigned)n);
    size_t i = 0;
    while (i < len) {
        unsigned char buf[64];
        ssize_t r = read(fd, buf, sizeof(buf));
        if (r <= 0) { close(fd); return -1; }
        for (ssize_t j = 0; j < r && i < len; j++) {
            if (buf[j] < limit) out[i++] = charset[buf[j] % n];
        }
    }
    out[len] = '\0';
    close(fd);
    return 0;
}

/* --- validation ------------------------------------------------------ */

int valid_share_name(const char *s) {
    size_t n = s ? strlen(s) : 0;
    if (n == 0 || n > 64) return 0;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if (!(isalnum(c) || c == '.' || c == '_' || c == '-')) return 0;
    }
    if (s[0] == '.') return 0;
    /* section names with special meaning to Samba */
    if (strcasecmp(s, "global") == 0 || strcasecmp(s, "homes") == 0 ||
        strcasecmp(s, "printers") == 0 || strcasecmp(s, "print$") == 0)
        return 0;
    return 1;
}

static int all_printable_ascii(const char *s) {
    for (const unsigned char *p = (const unsigned char *)s; *p; p++)
        if (*p < 0x20 || *p > 0x7e) return 0;
    return 1;
}

int valid_ssid(const char *s) {
    size_t n = s ? strlen(s) : 0;
    return n >= 1 && n <= 32 && all_printable_ascii(s);
}

int valid_wifi_password(const char *s) {
    size_t n = s ? strlen(s) : 0;
    return n >= 8 && n <= 63 && all_printable_ascii(s);
}

int valid_host_token(const char *s) {
    size_t n = s ? strlen(s) : 0;
    if (n == 0 || n > 253) return 0;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if (!(isalnum(c) || c == '.' || c == '_' || c == '-')) return 0;
    }
    return 1;
}

int valid_path_for_conf(const char *s) {
    if (!s || !*s) return 0;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++)
        if (*p < 0x20 || *p == 0x7f) return 0;
    return 1;
}

/* --- processes ------------------------------------------------------- */

int pid_is_alive(int pid) {
    if (pid <= 1) return 0;
    char path[64], buf[512];
    snprintf(path, sizeof(path), "/proc/%d/stat", pid);
    FILE *f = fopen(path, "r");
    if (!f) return 0;
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    buf[n] = '\0';
    /* "pid (comm) S ..." - comm may itself contain spaces/parens, so
     * anchor on the LAST ')' */
    char *rp = strrchr(buf, ')');
    if (!rp || rp[1] != ' ') return 0;
    char state = rp[2];
    return state != 'Z' && state != 'X';   /* zombie/dead: not running */
}

int pid_comm_is(int pid, const char *comm) {
    if (!pid_is_alive(pid)) return 0;
    char path[64], buf[64];
    snprintf(path, sizeof(path), "/proc/%d/comm", pid);
    FILE *f = fopen(path, "r");
    if (!f) return 0;
    int ok = (fgets(buf, sizeof(buf), f) != NULL);
    fclose(f);
    if (!ok) return 0;
    chomp(buf);
    return strcmp(buf, comm) == 0;
}
