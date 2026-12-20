#ifndef GLIDEFS_COMMON_H
#define GLIDEFS_COMMON_H

#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* Overridable at compile time (-D) so tests can run unprivileged without
 * touching a real share's state. */
#ifndef GLIDEFS_RUN_DIR
#define GLIDEFS_RUN_DIR    "/run/glidefs"
#endif
#define GLIDEFS_STATE_FILE GLIDEFS_RUN_DIR "/glidefs.state"
#define GLIDEFS_SMB_CONF   GLIDEFS_RUN_DIR "/smb.conf"
#define GLIDEFS_LOG_DIR    GLIDEFS_RUN_DIR "/logs"

/* The hotspot subnet is fixed by hotspotctl (dnsmasq/hostapd config). */
#define GLIDEFS_HOST_IP    "192.168.42.1"
#define GLIDEFS_LAN_SUBNET "192.168.42.0/24"
/* Tailscale's CGNAT range (IPv4) and ULA range (IPv6). */
#define GLIDEFS_TS_SUBNET4 "100.64.0.0/10"
#define GLIDEFS_TS_SUBNET6 "fd7a:115c:a1e0::/48"

#ifndef GLIDEFS_DASH_PORT
#define GLIDEFS_DASH_PORT  8090
#endif
#define GLIDEFS_SMB_PORT   445
#define GLIDEFS_VERSION    "0.2.0"

#define CLIENT_STATE_DIR_FMT  "%s/.glidefs"
#define CLIENT_STATE_FILE_FMT "%s/.glidefs/mounts"

/* --- logging -------------------------------------------------------- */
void log_info(const char *fmt, ...);
void log_ok(const char *fmt, ...);
void log_warn(const char *fmt, ...);
void log_err(const char *fmt, ...);

/* --- running shell commands ------------------------------------------
 * Both return the command's exit status (0 = success), 128+N if it was
 * killed by signal N, or -1 if it could not be run / was too long.
 * ANY user-supplied value interpolated into a command MUST go through
 * shell_quote() first. */
int run_cmd(const char *fmt, ...);
int run_cmd_silent(const char *fmt, ...);

/* Wraps `in` in single quotes, escaping embedded single quotes, so it
 * is safe as one shell word. Returns 0, or -1 if `out` is too small. */
int shell_quote(const char *in, char *out, size_t outlen);

/* --- filesystem / privileges ---------------------------------------- */
int  ensure_dir(const char *path);             /* mkdir -p, 0755 */
void require_root(const char *argv0);          /* exits(1) if not root */
void chomp(char *s);

/* --- randomness ------------------------------------------------------ */
/* Fills out[0..len-1] with characters drawn uniformly from `charset`
 * using the kernel CSPRNG, then NUL-terminates (out must hold len+1).
 * Returns 0 on success, -1 on failure. */
int util_random_string(char *out, size_t len, const char *charset);

/* --- input validation (all return 1 if valid, 0 otherwise) ---------- */
int valid_share_name(const char *s);    /* [A-Za-z0-9._-]{1,64}, not a reserved Samba section */
int valid_ssid(const char *s);          /* 1-32 printable ASCII */
int valid_wifi_password(const char *s); /* 8-63 printable ASCII (WPA2 passphrase) */
int valid_host_token(const char *s);    /* IPv4 address or DNS name, safe charset */
int valid_path_for_conf(const char *s); /* no control characters (smb.conf injection) */

/* --- processes ------------------------------------------------------- */
/* 1 if the process exists and is not a zombie. */
int pid_is_alive(int pid);

/* 1 if pid is alive AND its /proc comm equals `comm` (guards against
 * signalling a recycled PID that now belongs to something else). */
int pid_comm_is(int pid, const char *comm);

#endif
