#include "common.h"
#include "network.h"
#include <sys/stat.h>

#define TS_SOCKET "/var/run/tailscale/tailscaled.sock"

int tailscale_available(void) {
    return system("command -v tailscale > /dev/null 2>&1") == 0;
}

int tailscale_self_ip(char out_ip[TS_IP_MAXLEN]) {
    out_ip[0] = '\0';
    if (!tailscale_available()) return 1;

    FILE *fp = popen("tailscale ip -4 2>/dev/null", "r");
    if (!fp) return 1;
    char line[TS_IP_MAXLEN] = "";
    int ok = (fgets(line, sizeof(line), fp) != NULL);
    pclose(fp);
    if (!ok) return 1;
    chomp(line);
    if (strlen(line) == 0) return 1;
    snprintf(out_ip, TS_IP_MAXLEN, "%s", line);
    return 0;
}

int tailscale_is_up(char out_ip[TS_IP_MAXLEN]) {
    char ip[TS_IP_MAXLEN];
    if (!tailscale_available()) return 0;
    /* `tailscale status` exits 0 only when connected; stopped, logged
     * out and "daemon not running" are all non-zero. */
    if (run_cmd_silent("tailscale status") != 0) return 0;
    if (tailscale_self_ip(ip) != 0) return 0;
    if (out_ip) snprintf(out_ip, TS_IP_MAXLEN, "%s", ip);
    return 1;
}

/* Wait for the tailscaled control socket to appear. */
static int wait_for_daemon(int seconds) {
    struct stat sb;
    for (int i = 0; i < seconds * 4; i++) {
        if (stat(TS_SOCKET, &sb) == 0) return 1;
        usleep(250000);
    }
    return 0;
}

int tailscale_up(const char *authkey, const char *hostname, int *brought_up) {
    if (brought_up) *brought_up = 0;

    if (!tailscale_available()) {
        log_err("The 'tailscale' CLI was not found. Install it first (see 'glidefsctl deps --with-mesh').");
        return 1;
    }

    /* Already on a tailnet (the common case on a laptop that uses
     * Tailscale anyway): reuse it. Calling `tailscale up` again with
     * different flags would fail, and tearing it down at unshare would
     * disconnect the user from their own tailnet. */
    char ip[TS_IP_MAXLEN];
    if (tailscale_is_up(ip)) {
        log_ok("Tailscale already connected (%s) - using the existing session.", ip);
        return 0;
    }

    if (!authkey || !*authkey) {
        log_err("This machine isn't connected to Tailscale, and no auth key was given.");
        log_err("Pass one with -k <authkey>, or run 'sudo tailscale up' first.");
        return 1;
    }

    /* Start the daemon if it isn't there. Best-effort: it may be
     * managed by something other than systemd. */
    if (!wait_for_daemon(1)) {
        log_info("Starting tailscaled...");
        run_cmd_silent("systemctl start tailscaled");
        if (!wait_for_daemon(8)) {
            log_err("tailscaled isn't running and couldn't be started.");
            log_err("Start it yourself (e.g. 'sudo systemctl enable --now tailscaled') and retry.");
            return 1;
        }
    }

    char qkey[512], qhost[512];
    if (shell_quote(authkey, qkey, sizeof(qkey)) != 0) {
        log_err("Auth key is too long.");
        return 1;
    }

    log_info("Logging in to Tailscale...");
    /* --reset: if the node was configured before with non-default
     * flags, a plain `tailscale up` refuses to run. `timeout` guards
     * against it waiting forever for an interactive login. */
    int rc;
    if (hostname && *hostname) {
        if (shell_quote(hostname, qhost, sizeof(qhost)) != 0) {
            log_err("Hostname is too long.");
            return 1;
        }
        rc = run_cmd("timeout 60 tailscale up --reset --authkey=%s --hostname=%s 2>&1", qkey, qhost);
    } else {
        rc = run_cmd("timeout 60 tailscale up --reset --authkey=%s 2>&1", qkey);
    }
    if (rc != 0) {
        log_err("'tailscale up' failed (exit %d). Check that the auth key is valid, not expired,", rc);
        log_err("and (if it's single-use) hasn't already been used.");
        return 1;
    }

    /* the address can lag the command returning by a moment */
    for (int i = 0; i < 40; i++) {
        if (tailscale_self_ip(ip) == 0) break;
        usleep(250000);
    }
    if (brought_up) *brought_up = 1;
    log_ok("Tailscale is up.");
    return 0;
}

int tailscale_down(void) {
    if (!tailscale_available()) return 0;
    return run_cmd_silent("tailscale down");
}
