/*
 * Unit / component tests for GlideFS. Built by tests/test_runner.sh with
 *   -DGLIDEFS_RUN_DIR=<tmp> -DGLIDEFS_DASH_PORT=<port>
 * so it needs no root and never touches a real share's state.
 */
#include "common.h"
#include "state.h"
#include "share.h"
#include "dashboard.h"

#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <signal.h>
#include <time.h>
#include <errno.h>

/* exposed by dashboard.c for testing */
void dashboard_build_status_json(char *out, size_t outlen);

static int passed = 0, failed = 0;

#define CHECK(name, cond) do { \
    if (cond) { passed++; printf("  PASS  %s\n", name); } \
    else      { failed++; printf("  FAIL  %s   (%s:%d)\n", name, __FILE__, __LINE__); } \
} while (0)

static int file_contains(const char *path, const char *needle) {
    FILE *f = fopen(path, "r");
    if (!f) return 0;
    char buf[16384]; size_t n = fread(buf, 1, sizeof(buf) - 1, f); buf[n] = '\0'; fclose(f);
    return strstr(buf, needle) != NULL;
}

static int count_in_file(const char *path, const char *needle) {
    FILE *f = fopen(path, "r");
    if (!f) return -1;
    char buf[16384]; size_t n = fread(buf, 1, sizeof(buf) - 1, f); buf[n] = '\0'; fclose(f);
    int c = 0;
    for (char *p = buf; (p = strstr(p, needle)); p += strlen(needle)) c++;
    return c;
}

/* is `text` a valid JSON document? (delegates to python3 when available) */
static int json_valid(const char *text) {
    if (system("command -v python3 >/dev/null 2>&1") != 0) return -1;   /* unknown */
    char path[] = "/tmp/glidefs-json-XXXXXX";
    int fd = mkstemp(path);
    if (fd < 0) return -1;
    if (write(fd, text, strlen(text)) < 0) { close(fd); return -1; }
    close(fd);
    char cmd[256];
    snprintf(cmd, sizeof(cmd), "python3 -c 'import json,sys; json.load(open(sys.argv[1]))' %s >/dev/null 2>&1", path);
    int rc = system(cmd);
    unlink(path);
    return rc == 0;
}

/* minimal HTTP request against the test dashboard; returns status code, fills body */
static int http_get(const char *method, const char *path, char *body, size_t blen) {
    int s = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(GLIDEFS_DASH_PORT) };
    inet_pton(AF_INET, "127.0.0.1", &a.sin_addr);
    struct timeval tv = { 10, 0 };
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    if (connect(s, (struct sockaddr *)&a, sizeof(a)) != 0) { close(s); return -1; }
    char req[512];
    snprintf(req, sizeof(req), "%s %s HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n", method, path);
    if (write(s, req, strlen(req)) < 0) { close(s); return -1; }
    size_t used = 0; ssize_t n;
    while ((n = read(s, body + used, blen - 1 - used)) > 0) used += (size_t)n;
    body[used] = '\0';
    close(s);
    int code = -1;
    sscanf(body, "HTTP/1.1 %d", &code);
    return code;
}

static void test_shell_quote(void) {
    char o[64];
    puts("shell_quote");
    CHECK("plain word",             shell_quote("abc", o, sizeof o) == 0 && strcmp(o, "'abc'") == 0);
    CHECK("empty string",           shell_quote("", o, sizeof o) == 0 && strcmp(o, "''") == 0);
    CHECK("embedded single quote",  shell_quote("a'b", o, sizeof o) == 0 && strcmp(o, "'a'\\''b'") == 0);
    CHECK("metacharacters inert",   shell_quote("$(x); `y` | z", o, sizeof o) == 0 && strcmp(o, "'$(x); `y` | z'") == 0);
    CHECK("too long -> error",      shell_quote("0123456789012345678901234567890123456789012345678901234567890123456789", o, sizeof o) == -1);
    CHECK("exact-fit boundary safe",shell_quote("0123456789", o, 13) == 0 && shell_quote("0123456789", o, 12) == -1);
}

static void test_validators(void) {
    puts("input validators");
    CHECK("share: ordinary names",  valid_share_name("team") && valid_share_name("my-share_2.0"));
    CHECK("share: empty rejected",  !valid_share_name("") && !valid_share_name(NULL));
    CHECK("share: space rejected",  !valid_share_name("a b"));
    CHECK("share: ']' (conf injection)", !valid_share_name("a]b") && !valid_share_name("x]\n[global"));
    CHECK("share: path traversal",  !valid_share_name("../x") && !valid_share_name("a/b"));
    CHECK("share: leading dot",     !valid_share_name(".hidden"));
    CHECK("share: reserved sections", !valid_share_name("global") && !valid_share_name("HOMES") && !valid_share_name("printers"));
    CHECK("share: 64 ok / 65 rejected",
          valid_share_name("aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa") &&
          !valid_share_name("aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"));
    CHECK("ssid: 1..32 printable",  valid_ssid("a") && valid_ssid("Cafe's Net") && !valid_ssid("") && !valid_ssid("a\nb"));
    CHECK("ssid: 33 rejected",      !valid_ssid("123456789012345678901234567890123"));
    CHECK("wifi pw: 8..63",         valid_wifi_password("12345678") && !valid_wifi_password("1234567"));
    CHECK("wifi pw: control chars", !valid_wifi_password("pass\nword1"));
    CHECK("host: ip / dns ok",      valid_host_token("100.64.1.7") && valid_host_token("box.tail1234.ts.net"));
    CHECK("host: injection rejected", !valid_host_token("a;b") && !valid_host_token("$(x)") && !valid_host_token("a b") && !valid_host_token(""));
    CHECK("conf path: control chars", valid_path_for_conf("/srv/x y") && !valid_path_for_conf("/srv/x\n[global]"));
}

static void test_random(void) {
    puts("util_random_string (CSPRNG)");
    static const char cs[] = "abcdefghjkmnpqrstuvwxyzABCDEFGHJKMNPQRSTUVWXYZ23456789";
    char a[16], b[16];
    CHECK("generates", util_random_string(a, 12, cs) == 0 && strlen(a) == 12);
    int all_in = 1;
    for (int i = 0; i < 12; i++) if (!strchr(cs, a[i])) all_in = 0;
    CHECK("only charset characters", all_in);
    util_random_string(b, 12, cs);
    CHECK("two draws differ", strcmp(a, b) != 0);

    /* uniformity: 54 symbols, 108000 draws => ~2000 each; flag gross bias only */
    long counts[256] = {0};
    char buf[1001];
    for (int i = 0; i < 108; i++) {
        util_random_string(buf, 1000, cs);
        for (int j = 0; j < 1000; j++) counts[(unsigned char)buf[j]]++;
    }
    long mn = 1 << 30, mx = 0; size_t n = strlen(cs);
    for (size_t i = 0; i < n; i++) { long c = counts[(unsigned char)cs[i]]; if (c < mn) mn = c; if (c > mx) mx = c; }
    CHECK("roughly uniform (no modulo bias)", mn > 1700 && mx < 2300);
    CHECK("rejects bad charset", util_random_string(a, 4, "") == -1);
}

static void test_state(void) {
    puts("state persistence");
    GlideState w, r;
    memset(&w, 0, sizeof w);
    snprintf(w.share_name, sizeof w.share_name, "team");
    snprintf(w.share_path, sizeof w.share_path, "/srv/with space/\xc3\xa9");
    snprintf(w.ssid, sizeof w.ssid, "Net");
    snprintf(w.iface, sizeof w.iface, "wlan0");
    snprintf(w.ts_ip, sizeof w.ts_ip, "100.64.1.7");
    w.mesh_only = 0; w.ts_owned = 1; w.smbd_pid = 111; w.dashboard_pid = 222;

    CHECK("write ok", state_write(&w) == 0);
    CHECK("read ok",  state_read(&r) == 0);
    CHECK("round-trips all fields",
          !strcmp(r.share_name, w.share_name) && !strcmp(r.share_path, w.share_path) &&
          !strcmp(r.ssid, w.ssid) && !strcmp(r.iface, w.iface) && !strcmp(r.ts_ip, w.ts_ip) &&
          r.mesh_only == 0 && r.ts_owned == 1 && r.smbd_pid == 111 && r.dashboard_pid == 222);

    struct stat sb;
    CHECK("mode 0644 (status works unprivileged)", stat(GLIDEFS_STATE_FILE, &sb) == 0 && (sb.st_mode & 0777) == 0644);
    CHECK("contains no password", !file_contains(GLIDEFS_STATE_FILE, "PASSWORD") && !file_contains(GLIDEFS_STATE_FILE, "pass"));
    char tmp[300]; snprintf(tmp, sizeof tmp, "%s.tmp", GLIDEFS_STATE_FILE);
    CHECK("no temp file left behind", stat(tmp, &sb) != 0);

    FILE *f = fopen(GLIDEFS_STATE_FILE, "a");   /* an older version's keys must be ignored, not break parsing */
    fputs("PASSWORD=oldversion\nTRANSPORT=1\nGARBAGE\n", f); fclose(f);
    CHECK("tolerates unknown/legacy keys", state_read(&r) == 0 && !strcmp(r.share_name, "team"));

    w.mesh_only = 1; w.iface[0] = '\0'; w.ssid[0] = '\0';
    state_write(&w); state_read(&r);
    CHECK("mesh-only round-trips", r.mesh_only == 1 && r.iface[0] == '\0');

    state_clear();
    CHECK("clear removes it", state_read(&r) == 1);
}

static void test_conf(void) {
    puts("smb.conf generation");
    CHECK("hotspot mode writes", share_write_conf("team", "/srv/data", 1) == 0);
    CHECK("  share section present",      file_contains(GLIDEFS_SMB_CONF, "[team]") && file_contains(GLIDEFS_SMB_CONF, "path = /srv/data"));
    CHECK("  guest + oplocks",             file_contains(GLIDEFS_SMB_CONF, "guest ok = yes") && file_contains(GLIDEFS_SMB_CONF, "oplocks = yes"));
    CHECK("  listens on all interfaces",   file_contains(GLIDEFS_SMB_CONF, "bind interfaces only = no"));
    CHECK("  default-deny + hotspot subnet", file_contains(GLIDEFS_SMB_CONF, "hosts deny = ALL") && file_contains(GLIDEFS_SMB_CONF, "192.168.42.0/24"));
    CHECK("  tailnet allowed",             file_contains(GLIDEFS_SMB_CONF, "100.64.0.0/10"));
    CHECK("  owns its ncalrpc dir",        file_contains(GLIDEFS_SMB_CONF, "ncalrpc dir ="));

    CHECK("mesh-only mode writes", share_write_conf("team", "/srv/data", 0) == 0);
    CHECK("  hotspot subnet NOT allowed",  !file_contains(GLIDEFS_SMB_CONF, "192.168.42.0/24") && file_contains(GLIDEFS_SMB_CONF, "100.64.0.0/10"));
    CHECK("  exactly one [global] and one [team] section", count_in_file(GLIDEFS_SMB_CONF, "[global]") == 1 && count_in_file(GLIDEFS_SMB_CONF, "[team]") == 1);

    CHECK("rejects ']' in share name",     share_write_conf("a]b", "/srv", 1) != 0);
    CHECK("rejects reserved name",         share_write_conf("global", "/srv", 1) != 0);
    CHECK("rejects newline in path",       share_write_conf("ok", "/srv\n[evil]\npath=/", 1) != 0);

    if (system("command -v testparm >/dev/null 2>&1") == 0) {
        share_write_conf("team", "/tmp", 1);
        CHECK("testparm accepts hotspot config", system("testparm -s " GLIDEFS_SMB_CONF " >/dev/null 2>&1") == 0);
        share_write_conf("team", "/tmp", 0);
        CHECK("testparm accepts mesh-only config", system("testparm -s " GLIDEFS_SMB_CONF " >/dev/null 2>&1") == 0);
    } else {
        puts("  SKIP  testparm not installed");
    }
}

static void test_dashboard_json(void) {
    puts("dashboard JSON");
    static char json[65536];
    GlideState st;

    memset(&st, 0, sizeof st);
    snprintf(st.share_name, sizeof st.share_name, "team");
    snprintf(st.share_path, sizeof st.share_path, "/srv/data");
    snprintf(st.ssid, sizeof st.ssid, "Net");
    snprintf(st.iface, sizeof st.iface, "wlan0");
    state_write(&st);
    dashboard_build_status_json(json, sizeof json);
    CHECK("hotspot: mode + host_ip", strstr(json, "\"mode\":\"hotspot\"") && strstr(json, "\"host_ip\":\"192.168.42.1\""));
    int v = json_valid(json);
    CHECK("hotspot: valid JSON", v != 0);

    snprintf(st.ts_ip, sizeof st.ts_ip, "100.64.1.7");
    state_write(&st);
    dashboard_build_status_json(json, sizeof json);
    CHECK("hotspot+mesh: mode + tailscale_ip", strstr(json, "\"mode\":\"hotspot+mesh\"") && strstr(json, "\"tailscale_ip\":\"100.64.1.7\""));

    st.iface[0] = '\0'; st.ssid[0] = '\0'; st.mesh_only = 1;
    state_write(&st);
    dashboard_build_status_json(json, sizeof json);
    CHECK("mesh-only: mode, mesh_only, host_ip is the tailnet IP",
          strstr(json, "\"mode\":\"mesh-only\"") && strstr(json, "\"mesh_only\":true") && strstr(json, "\"host_ip\":\"100.64.1.7\""));
    CHECK("mesh-only: does not claim a hotspot interface", strstr(json, "\"iface\":\"tailscale0\""));

    /* hostile / odd content must never break the document */
    memset(&st, 0, sizeof st);
    snprintf(st.share_name, sizeof st.share_name, "x\"y\\z");
    snprintf(st.share_path, sizeof st.share_path, "/srv/\xff\xfe-bad-utf8-\"q\"\\ \t tab");
    snprintf(st.iface, sizeof st.iface, "wlan0");
    state_write(&st);
    dashboard_build_status_json(json, sizeof json);
    v = json_valid(json);
    CHECK("quotes, backslashes, invalid UTF-8 -> still valid JSON", v != 0);
    state_clear();
}

static void test_dashboard_http(void) {
    puts("dashboard HTTP server");
    GlideState st;
    memset(&st, 0, sizeof st);
    snprintf(st.share_name, sizeof st.share_name, "team");
    snprintf(st.share_path, sizeof st.share_path, "/srv/data");
    snprintf(st.iface, sizeof st.iface, "lo");
    state_write(&st);

    int pid = dashboard_start();
    CHECK("starts (port bound in the parent)", pid > 0);
    if (pid <= 0) return;

    int again = dashboard_start();
    CHECK("second start on the same port fails cleanly (no silent success)", again == -1);

    static char body[131072];
    CHECK("GET / -> 200 with the page", http_get("GET", "/", body, sizeof body) == 200 && strstr(body, "GlideFS"));
    CHECK("page includes the mesh card", strstr(body, "meshStatus") != NULL);
    CHECK("page escapes untrusted cells", strstr(body, "esc(d.ip)") != NULL);
    CHECK("GET /api/status -> 200 JSON", http_get("GET", "/api/status", body, sizeof body) == 200 && strstr(body, "application/json"));
    CHECK("HEAD / -> 200", http_get("HEAD", "/", body, sizeof body) == 200);
    CHECK("unknown path -> 404", http_get("GET", "/nope", body, sizeof body) == 404);
    CHECK("POST -> 405", http_get("POST", "/", body, sizeof body) == 405);
    CHECK("query string ignored", http_get("GET", "/api/status?x=1", body, sizeof body) == 200);

    /* a client that connects and never sends anything must not block others */
    int idle = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(GLIDEFS_DASH_PORT) };
    inet_pton(AF_INET, "127.0.0.1", &a.sin_addr);
    connect(idle, (struct sockaddr *)&a, sizeof a);
    struct timespec t0, t1; clock_gettime(CLOCK_MONOTONIC, &t0);
    int code = http_get("GET", "/api/status", body, sizeof body);
    clock_gettime(CLOCK_MONOTONIC, &t1);
    double dt = (t1.tv_sec - t0.tv_sec) + (t1.tv_nsec - t0.tv_nsec) / 1e9;
    close(idle);
    CHECK("idle connection does not stall the dashboard (<5s)", code == 200 && dt < 5.0);

    kill(pid, SIGTERM);
    int status; waitpid(pid, &status, 0);
    state_clear();
}

static void test_pid_guard(void) {
    puts("pid safety");
    CHECK("rejects pid <= 1",           !pid_comm_is(0, "x") && !pid_comm_is(1, "systemd") && !pid_comm_is(-5, "x"));
    CHECK("rejects dead pid",           !pid_comm_is(999999, "smbd"));
    CHECK("rejects live pid, wrong name", !pid_comm_is((int)getpid(), "smbd"));
    CHECK("live process counts as alive",   pid_is_alive((int)getpid()));

    /* a killed-but-unreaped child is a zombie: it must read as NOT running */
    pid_t c = fork();
    if (c == 0) { pause(); _exit(0); }
    usleep(100000);
    CHECK("running child is alive", pid_is_alive((int)c));
    kill(c, SIGKILL);
    usleep(200000);                       /* dead, but we have not wait()ed yet */
    CHECK("zombie is NOT alive", !pid_is_alive((int)c));
    int st; waitpid(c, &st, 0);
    CHECK("reaped pid is NOT alive", !pid_is_alive((int)c));
}

int main(void) {
    ensure_dir(GLIDEFS_RUN_DIR);
    test_shell_quote();
    test_validators();
    test_random();
    test_pid_guard();
    test_state();
    test_conf();
    test_dashboard_json();
    test_dashboard_http();
    printf("\nunit tests: %d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
