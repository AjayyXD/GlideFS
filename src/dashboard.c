#include "common.h"
#include "dashboard.h"
#include "state.h"
#include "dashboard_html.h"

#include <sys/socket.h>
#include <sys/wait.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <signal.h>
#include <time.h>
#include <errno.h>
#include <fcntl.h>
#include <ctype.h>
#include <stdarg.h>
#include <stdint.h>

#define REQ_BUF 4096
#define CLIENT_TIMEOUT_SEC 2

/* --- bounded string builder ---------------------------------------- */

typedef struct { char *buf; size_t cap, len; } SB;

static void sb_init(SB *sb, char *buf, size_t cap) { sb->buf = buf; sb->cap = cap; sb->len = 0; if (cap) buf[0] = '\0'; }

static void sb_appendf(SB *sb, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void sb_appendf(SB *sb, const char *fmt, ...) {
    if (sb->len + 1 >= sb->cap) return;
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(sb->buf + sb->len, sb->cap - sb->len, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    if ((size_t)n >= sb->cap - sb->len) sb->len = sb->cap - 1;   /* truncated */
    else sb->len += (size_t)n;
}

/* room left for one more JSON object? */
static int sb_has_room(const SB *sb, size_t need) { return sb->len + need + 2 < sb->cap; }

/* --- helpers -------------------------------------------------------- */

/* length of the valid UTF-8 sequence starting at s, or 0 if invalid */
static int utf8_len(const unsigned char *s) {
    if (s[0] < 0x80) return 1;
    if (s[0] >= 0xC2 && s[0] <= 0xDF && (s[1] & 0xC0) == 0x80) return 2;
    if (s[0] >= 0xE0 && s[0] <= 0xEF && (s[1] & 0xC0) == 0x80 && (s[2] & 0xC0) == 0x80) return 3;
    if (s[0] >= 0xF0 && s[0] <= 0xF4 && (s[1] & 0xC0) == 0x80 && (s[2] & 0xC0) == 0x80 &&
        (s[3] & 0xC0) == 0x80) return 4;
    return 0;
}

/* Escape `in` for use inside a JSON string. Invalid UTF-8 is replaced
 * with '?' - one bad byte (an odd filename in smbstatus output) must
 * not make JSON.parse fail and blank the whole dashboard. */
static void json_escape(const char *in, char *out, size_t outlen) {
    size_t o = 0;
    const unsigned char *p = (const unsigned char *)in;
    while (*p && o + 7 < outlen) {
        unsigned char c = *p;
        if (c == '"' || c == '\\') { out[o++] = '\\'; out[o++] = (char)c; p++; }
        else if (c == '\n')        { out[o++] = '\\'; out[o++] = 'n'; p++; }
        else if (c == '\t')        { out[o++] = '\\'; out[o++] = 't'; p++; }
        else if (c < 0x20 || c == 0x7f) { p++; }                 /* drop control chars */
        else if (c < 0x80)         { out[o++] = (char)c; p++; }
        else {
            int l = utf8_len(p);
            if (l == 0) { out[o++] = '?'; p++; }
            else { memcpy(out + o, p, (size_t)l); o += (size_t)l; p += l; }
        }
    }
    out[o] = '\0';
}

static void run_capture(const char *cmd, char *out, size_t outlen) {
    out[0] = '\0';
    FILE *fp = popen(cmd, "r");
    if (!fp) return;
    size_t used = 0;
    char line[512];
    while (fgets(line, sizeof(line), fp) && used < outlen - 1) {
        size_t l = strlen(line);
        if (used + l >= outlen - 1) l = outlen - 1 - used;
        memcpy(out + used, line, l);
        used += l;
    }
    out[used] = '\0';
    pclose(fp);
}

static int looks_like_ipv4(const char *s) {
    int dots = 0;
    if (!*s) return 0;
    for (; *s; s++) {
        if (*s == '.') dots++;
        else if (!isdigit((unsigned char)*s)) return 0;
    }
    return dots == 3;
}

/* Devices on the hotspot, from `ip neighbour` (valid interface names
 * only - the name comes from our own state file, but be strict). */
static void build_devices_json(const char *iface, char *out, size_t outlen, int *count_out) {
    SB sb; sb_init(&sb, out, outlen);
    int count = 0;
    sb_appendf(&sb, "[");

    for (const char *c = iface; *c; c++)
        if (!(isalnum((unsigned char)*c) || *c == '_' || *c == '-' || *c == '.')) { iface = ""; break; }

    if (*iface) {
        char cmd[128];
        snprintf(cmd, sizeof(cmd), "ip neighbour show dev %s 2>/dev/null", iface);
        FILE *fp = popen(cmd, "r");
        if (fp) {
            char line[256];
            int first = 1;
            while (fgets(line, sizeof(line), fp)) {
                char tok[8][64];
                int n = sscanf(line, "%63s %63s %63s %63s %63s %63s",
                               tok[0], tok[1], tok[2], tok[3], tok[4], tok[5]);
                if (n < 1) continue;
                const char *mac = "-";
                for (int i = 1; i < n - 1; i++)
                    if (strcmp(tok[i], "lladdr") == 0) mac = tok[i + 1];
                const char *state = tok[n - 1];
                if (strcmp(state, "FAILED") == 0) continue;
                /* only IPv4 devices; link-local IPv6 neighbours are noise */
                if (!looks_like_ipv4(tok[0])) continue;

                char ip_e[128], mac_e[128], st_e[64];
                json_escape(tok[0], ip_e, sizeof(ip_e));
                json_escape(mac, mac_e, sizeof(mac_e));
                json_escape(state, st_e, sizeof(st_e));
                if (!sb_has_room(&sb, 320)) break;
                sb_appendf(&sb, "%s{\"ip\":\"%s\",\"mac\":\"%s\",\"name\":\"\",\"state\":\"%s\"}",
                           first ? "" : ",", ip_e, mac_e, st_e);
                first = 0;
                count++;
            }
            pclose(fp);
        }
    }
    sb_appendf(&sb, "]");
    *count_out = count;
}

/* Mesh peers from `tailscale status` for shares with no hotspot
 * interface to query. Skips our own row. */
static void build_ts_peers_json(const char *self_ip, char *out, size_t outlen, int *count_out) {
    SB sb; sb_init(&sb, out, outlen);
    int count = 0;
    sb_appendf(&sb, "[");

    FILE *fp = popen("tailscale status 2>/dev/null", "r");
    if (fp) {
        char line[512];
        int first = 1;
        while (fgets(line, sizeof(line), fp)) {
            char ip[64] = "", host[128] = "";
            if (sscanf(line, "%63s %127s", ip, host) < 2) continue;
            if (!looks_like_ipv4(ip)) continue;               /* headers / notices */
            if (self_ip && strcmp(ip, self_ip) == 0) continue; /* ourselves */

            const char *state = strstr(line, "offline") ? "OFFLINE" : "ONLINE";
            char ip_e[128], host_e[256];
            json_escape(ip, ip_e, sizeof(ip_e));
            json_escape(host, host_e, sizeof(host_e));
            if (!sb_has_room(&sb, 480)) break;
            sb_appendf(&sb, "%s{\"ip\":\"%s\",\"mac\":\"-\",\"name\":\"%s\",\"state\":\"%s\"}",
                       first ? "" : ",", ip_e, host_e, state);
            first = 0;
            count++;
        }
        pclose(fp);
    }
    sb_appendf(&sb, "]");
    *count_out = count;
}

static double read_iface_counter(const char *iface, const char *which) {
    char path[160];
    snprintf(path, sizeof(path), "/sys/class/net/%s/statistics/%s", iface, which);
    FILE *f = fopen(path, "r");
    if (!f) return -1;
    double v = -1;
    if (fscanf(f, "%lf", &v) != 1) v = -1;
    fclose(f);
    return v;
}

static void get_throughput(const char *iface, double *rx_bps, double *tx_bps) {
    static double last_rx = -1, last_tx = -1;
    static struct timespec last_ts = {0, 0};

    double rx = read_iface_counter(iface, "rx_bytes");
    double tx = read_iface_counter(iface, "tx_bytes");
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);

    *rx_bps = 0;
    *tx_bps = 0;

    if (rx >= 0 && tx >= 0 && last_rx >= 0 && last_ts.tv_sec != 0) {
        double dt = (now.tv_sec - last_ts.tv_sec) + (now.tv_nsec - last_ts.tv_nsec) / 1e9;
        if (dt > 0.1) {
            double drx = rx - last_rx;
            double dtx = tx - last_tx;
            if (drx >= 0) *rx_bps = drx / dt;
            if (dtx >= 0) *tx_bps = dtx / dt;
        }
    }
    if (rx >= 0) last_rx = rx;
    if (tx >= 0) last_tx = tx;
    last_ts = now;
}

/* Build the /api/status document. Exposed (non-static) so tests can
 * call it without a socket. */
void dashboard_build_status_json(char *out, size_t outlen);

void dashboard_build_status_json(char *out, size_t outlen) {
    GlideState st;
    state_read(&st);

    int has_hotspot = (strlen(st.iface) > 0);
    int has_mesh    = (strlen(st.ts_ip) > 0);
    int mesh_only   = st.mesh_only || (!has_hotspot && has_mesh);

    char devices[12288];
    int devcount = 0;
    if (has_hotspot)      build_devices_json(st.iface, devices, sizeof(devices), &devcount);
    else if (mesh_only)   build_ts_peers_json(st.ts_ip, devices, sizeof(devices), &devcount);
    else                  snprintf(devices, sizeof(devices), "[]");

    /* sample the hotspot interface, or tailscale0 when there isn't one */
    const char *stats_iface = has_hotspot ? st.iface : (mesh_only ? "tailscale0" : "lo");
    double rx_bps = 0, tx_bps = 0;
    get_throughput(stats_iface, &rx_bps, &tx_bps);

    char sessions_raw[4096], locks_raw[4096];
    run_capture("smbstatus -p 2>/dev/null", sessions_raw, sizeof(sessions_raw));
    run_capture("smbstatus -L 2>/dev/null", locks_raw, sizeof(locks_raw));

    char sessions_esc[9000], locks_esc[9000];
    json_escape(sessions_raw, sessions_esc, sizeof(sessions_esc));
    json_escape(locks_raw, locks_esc, sizeof(locks_esc));

    char ssid_e[160], name_e[300], path_e[5000], ts_e[160], iface_e[100];
    json_escape(st.ssid, ssid_e, sizeof(ssid_e));
    json_escape(st.share_name, name_e, sizeof(name_e));
    json_escape(st.share_path, path_e, sizeof(path_e));
    json_escape(st.ts_ip, ts_e, sizeof(ts_e));
    json_escape(has_hotspot ? st.iface : (mesh_only ? "tailscale0" : ""), iface_e, sizeof(iface_e));

    const char *mode = mesh_only ? "mesh-only" : (has_mesh ? "hotspot+mesh" : "hotspot");
    /* the address clients should use to reach this host */
    char host_e[160];
    json_escape(has_hotspot ? GLIDEFS_HOST_IP : st.ts_ip, host_e, sizeof(host_e));

    SB sb; sb_init(&sb, out, outlen);
    sb_appendf(&sb,
        "{"
        "\"ssid\":\"%s\","
        "\"share_name\":\"%s\","
        "\"share_path\":\"%s\","
        "\"iface\":\"%s\","
        "\"host_ip\":\"%s\","
        "\"port\":%d,"
        "\"mode\":\"%s\","
        "\"tailscale_ip\":\"%s\","
        "\"mesh_only\":%s,"
        "\"throughput\":{\"rx_bps\":%.1f,\"tx_bps\":%.1f},"
        "\"devices\":%s,"
        "\"device_count\":%d,"
        "\"smb_sessions_raw\":\"%s\","
        "\"smb_locks_raw\":\"%s\""
        "}",
        ssid_e, name_e, path_e, iface_e, host_e, GLIDEFS_SMB_PORT, mode, ts_e,
        mesh_only ? "true" : "false",
        rx_bps, tx_bps, devices, devcount, sessions_esc, locks_esc);
}

/* --- tiny HTTP server ------------------------------------------------ */

static void send_all(int fd, const char *buf, size_t len) {
    size_t sent = 0;
    while (sent < len) {
        ssize_t n = write(fd, buf + sent, len - sent);
        if (n <= 0) return;
        sent += (size_t)n;
    }
}

/* Only the hotspot subnet, the tailnet and loopback may use the
 * dashboard - it binds every interface, so without this it would also
 * answer on the host's uplink network. */
static int peer_allowed(const struct sockaddr_in *a) {
    uint32_t ip = ntohl(a->sin_addr.s_addr);
    if ((ip >> 24) == 127) return 1;                       /* 127.0.0.0/8   */
    if ((ip & 0xFFFFFF00u) == 0xC0A82A00u) return 1;       /* 192.168.42.0/24 */
    if ((ip & 0xFFC00000u) == 0x64400000u) return 1;       /* 100.64.0.0/10 */
    return 0;
}

static void send_simple(int fd, int code, const char *text) {
    char resp[256];
    int n = snprintf(resp, sizeof(resp),
        "HTTP/1.1 %d %s\r\nContent-Type: text/plain\r\nConnection: close\r\n"
        "Content-Length: %zu\r\n\r\n%s", code, text, strlen(text), text);
    send_all(fd, resp, (size_t)n);
}

static void handle_client(int fd, const struct sockaddr_in *peer) {
    struct timeval tv = { CLIENT_TIMEOUT_SEC, 0 };
    /* A client that connects and then says nothing (browsers do this
     * with speculative connections) must not stall every other viewer. */
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

    if (!peer_allowed(peer)) { send_simple(fd, 403, "Forbidden"); close(fd); return; }

    char req[REQ_BUF];
    ssize_t n = read(fd, req, sizeof(req) - 1);
    if (n <= 0) { close(fd); return; }
    req[n] = '\0';

    char method[8] = "", path[256] = "";
    sscanf(req, "%7s %255s", method, path);
    char *q = strchr(path, '?');
    if (q) *q = '\0';

    int head_only = (strcmp(method, "HEAD") == 0);
    if (strcmp(method, "GET") != 0 && !head_only) {
        send_simple(fd, 405, "Method Not Allowed");
        close(fd);
        return;
    }

    if (strcmp(path, "/api/status") == 0) {
        static char json[65536];
        dashboard_build_status_json(json, sizeof(json));
        char hdr[256];
        int hlen = snprintf(hdr, sizeof(hdr),
            "HTTP/1.1 200 OK\r\n"
            "Content-Type: application/json\r\n"
            "Cache-Control: no-store\r\n"
            "X-Content-Type-Options: nosniff\r\n"
            "Connection: close\r\n"
            "Content-Length: %zu\r\n\r\n", strlen(json));
        send_all(fd, hdr, (size_t)hlen);
        if (!head_only) send_all(fd, json, strlen(json));
    } else if (strcmp(path, "/") == 0 || strcmp(path, "/index.html") == 0) {
        char hdr[320];
        int hlen = snprintf(hdr, sizeof(hdr),
            "HTTP/1.1 200 OK\r\n"
            "Content-Type: text/html; charset=utf-8\r\n"
            "X-Content-Type-Options: nosniff\r\n"
            "Content-Security-Policy: default-src 'self' 'unsafe-inline'\r\n"
            "Connection: close\r\n"
            "Content-Length: %u\r\n\r\n", DASHBOARD_HTML_LEN);
        send_all(fd, hdr, (size_t)hlen);
        if (!head_only) send_all(fd, DASHBOARD_HTML, DASHBOARD_HTML_LEN);
    } else {
        send_simple(fd, 404, "Not Found");
    }
    close(fd);
}

static void dashboard_loop(int srv) {
    signal(SIGCHLD, SIG_IGN);
    signal(SIGPIPE, SIG_IGN);
    for (;;) {
        struct sockaddr_in cli;
        socklen_t clilen = sizeof(cli);
        int fd = accept(srv, (struct sockaddr *)&cli, &clilen);
        if (fd < 0) continue;     /* EINTR, ECONNABORTED, ... */
        handle_client(fd, &cli);
    }
}

int dashboard_start(void) {
    int srv = socket(AF_INET, SOCK_STREAM, 0);
    if (srv < 0) { log_err("dashboard: socket() failed: %s", strerror(errno)); return -1; }
    int opt = 1;
    setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons(GLIDEFS_DASH_PORT);

    if (bind(srv, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        log_err("dashboard: cannot bind port %d: %s", GLIDEFS_DASH_PORT, strerror(errno));
        close(srv);
        return -1;
    }
    if (listen(srv, 16) != 0) {
        log_err("dashboard: listen() failed: %s", strerror(errno));
        close(srv);
        return -1;
    }

    pid_t pid = fork();
    if (pid < 0) { close(srv); return -1; }
    if (pid == 0) {
        setsid();
        int devnull = open("/dev/null", O_RDWR);
        if (devnull >= 0) {
            dup2(devnull, STDIN_FILENO);
            dup2(devnull, STDOUT_FILENO);
            dup2(devnull, STDERR_FILENO);
            if (devnull > 2) close(devnull);
        }
        dashboard_loop(srv);
        _exit(0);
    }
    close(srv);
    return pid;
}

int dashboard_stop(int pid) {
    if (pid <= 0) return 1;
    if (!pid_comm_is(pid, "glidefsctl")) return 0;   /* gone, or pid reused */
    kill(pid, SIGTERM);
    for (int i = 0; i < 30; i++) {
        int status;
        waitpid(pid, &status, WNOHANG);
        if (!pid_is_alive(pid)) return 0;
        usleep(100000);
    }
    if (pid_comm_is(pid, "glidefsctl")) kill(pid, SIGKILL);
    return 0;
}
