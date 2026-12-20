#include "common.h"
#include "client.h"
#include "deps.h"
#include <pwd.h>
#include <errno.h>
#include <sys/stat.h>

static struct passwd *invoking_pw(void) {
    const char *sudo_user = getenv("SUDO_USER");
    struct passwd *pw = NULL;
    if (sudo_user && *sudo_user) pw = getpwnam(sudo_user);
    if (!pw) pw = getpwuid(getuid());
    return pw;
}

void client_home_dir(char *out, size_t len) {
    struct passwd *pw = invoking_pw();
    if (pw && pw->pw_dir) { snprintf(out, len, "%s", pw->pw_dir); return; }
    const char *home = getenv("HOME");
    snprintf(out, len, "%s", home ? home : "/root");
}

static void invoking_ids(uid_t *uid, gid_t *gid) {
    struct passwd *pw = invoking_pw();
    if (pw) { *uid = pw->pw_uid; *gid = pw->pw_gid; }
    else    { *uid = getuid();   *gid = getgid(); }
}

/* --- ~/.glidefs/mounts bookkeeping: one "name|mountpoint" per line --- */

static void state_file_path(char *out, size_t len) {
    char home[256];
    client_home_dir(home, sizeof(home));
    snprintf(out, len, CLIENT_STATE_FILE_FMT, home);
}

/* rewrite the file without any entry for `name`, optionally adding one */
static void update_mounts(const char *name, const char *add_mountpoint) {
    char home[256], dir[300], file[340], tmp[360];
    client_home_dir(home, sizeof(home));
    snprintf(dir, sizeof(dir), CLIENT_STATE_DIR_FMT, home);
    ensure_dir(dir);
    uid_t uid; gid_t gid;
    invoking_ids(&uid, &gid);
    if (chown(dir, uid, gid) != 0) { /* best effort */ }
    state_file_path(file, sizeof(file));
    snprintf(tmp, sizeof(tmp), "%s.tmp", file);

    FILE *out = fopen(tmp, "w");
    if (!out) return;
    FILE *in = fopen(file, "r");
    if (in) {
        char line[700];
        while (fgets(line, sizeof(line), in)) {
            char ename[128];
            if (sscanf(line, "%127[^|]|", ename) == 1 && strcmp(ename, name) == 0) continue;
            fputs(line, out);
        }
        fclose(in);
    }
    if (add_mountpoint) fprintf(out, "%s|%s\n", name, add_mountpoint);
    fclose(out);
    if (chown(tmp, uid, gid) != 0) { /* best effort */ }
    rename(tmp, file);
}

static int lookup_mount(const char *name, char *mountpoint, size_t len) {
    char file[340];
    state_file_path(file, sizeof(file));
    FILE *f = fopen(file, "r");
    if (!f) return 1;
    char line[700];
    int found = 0;
    while (!found && fgets(line, sizeof(line), f)) {
        char ename[128], epath[512];
        if (sscanf(line, "%127[^|]|%511[^\n]", ename, epath) == 2 && strcmp(ename, name) == 0) {
            snprintf(mountpoint, len, "%s", epath);
            found = 1;
        }
    }
    fclose(f);
    return found ? 0 : 1;
}

/* --- helpers -------------------------------------------------------- */

static int is_mountpoint(const char *path) {
    char q[1100];
    if (shell_quote(path, q, sizeof(q)) != 0) return 0;
    return run_cmd_silent("mountpoint -q %s", q) == 0;
}

static int host_reachable(const char *host, int tries, int wait_flag_sec) {
    char q[300];
    if (shell_quote(host, q, sizeof(q)) != 0) return 0;
    for (int i = 0; i < tries; i++) {
        if (run_cmd_silent("ping -c1 -W%d %s", wait_flag_sec, q) == 0) return 1;
        if (i + 1 < tries) sleep(1);
    }
    return 0;
}

/* default mountpoint ~/GlideFS/<name>, created and owned by the user */
static int prepare_default_mountpoint(const char *name, char *mp, size_t mplen) {
    char home[256], base[300];
    client_home_dir(home, sizeof(home));
    snprintf(base, sizeof(base), "%s/GlideFS", home);
    snprintf(mp, mplen, "%s/%s", base, name);
    uid_t uid; gid_t gid;
    invoking_ids(&uid, &gid);
    if (ensure_dir(mp) != 0) return 1;
    if (chown(base, uid, gid) != 0) { /* best effort */ }
    if (chown(mp, uid, gid) != 0)   { /* best effort */ }
    return 0;
}

static int mount_and_record(const char *name, const char *host, const char *mountpoint_in) {
    char mp[512];
    if (mountpoint_in && *mountpoint_in) {
        snprintf(mp, sizeof(mp), "%s", mountpoint_in);
        if (ensure_dir(mp) != 0) { log_err("Cannot create mountpoint %s: %s", mp, strerror(errno)); return 1; }
    } else if (prepare_default_mountpoint(name, mp, sizeof(mp)) != 0) {
        log_err("Cannot create mountpoint under your home directory.");
        return 1;
    }

    if (is_mountpoint(mp)) {
        log_err("%s is already a mount point. Run 'glidefsctl disconnect %s' first.", mp, name);
        return 1;
    }

    uid_t uid; gid_t gid;
    invoking_ids(&uid, &gid);

    char unc[400], qunc[800], qmp[1100];
    snprintf(unc, sizeof(unc), "//%s/%s", host, name);
    if (shell_quote(unc, qunc, sizeof(qunc)) != 0 || shell_quote(mp, qmp, sizeof(qmp)) != 0) {
        log_err("Path too long.");
        return 1;
    }

    log_info("Mounting %s at %s...", unc, mp);
    int rc = run_cmd("mount -t cifs %s %s -o guest,vers=3.0,uid=%u,gid=%u,"
                     "iocharset=utf8,file_mode=0664,dir_mode=0775",
                     qunc, qmp, (unsigned)uid, (unsigned)gid);
    if (rc != 0) {
        log_err("Mount failed (exit %d). Check that the share name is exactly right and that the", rc);
        log_err("host is still sharing ('glidefsctl status' on the host). Kernel details: dmesg | tail");
        return 1;
    }

    update_mounts(name, mp);
    log_ok("Connected. '%s' is now available at %s", name, mp);
    return 0;
}

/* --- public API ------------------------------------------------------ */

int client_connect(const char *name, const char *ssid, const char *password,
                   const char *mountpoint) {
    if (!valid_share_name(name)) { log_err("Invalid share name '%s'.", name); return 1; }
    if (!deps_have_binary("mount.cifs")) {
        log_err("mount.cifs not found. Install cifs-utils (see 'glidefsctl deps --client').");
        return 1;
    }

    /* Already on the hotspot network (e.g. you joined by hand)? Then
     * there's nothing to join, and nmcli isn't needed. */
    if (host_reachable(GLIDEFS_HOST_IP, 1, 1)) {
        log_info("Host %s is already reachable - not joining WiFi again.", GLIDEFS_HOST_IP);
    } else {
        if (!deps_have_binary("nmcli")) {
            log_err("nmcli (NetworkManager) not found, so GlideFS can't join the hotspot for you.");
            log_err("Join WiFi network '%s' manually, then run this command again.", ssid);
            return 1;
        }
        char qssid[256], qpass[512];
        if (shell_quote(ssid, qssid, sizeof(qssid)) != 0 ||
            shell_quote(password, qpass, sizeof(qpass)) != 0) {
            log_err("SSID or password too long.");
            return 1;
        }
        log_info("Joining hotspot '%s'...", ssid);
        if (run_cmd("nmcli device wifi connect %s password %s 2>&1", qssid, qpass) != 0) {
            log_err("Could not join '%s'. Check the SSID and password, and that the host is in range.", ssid);
            return 1;
        }
        log_info("Waiting for host %s to respond...", GLIDEFS_HOST_IP);
        if (!host_reachable(GLIDEFS_HOST_IP, 15, 1)) {
            log_err("Joined the WiFi network but can't reach the GlideFS host at %s.", GLIDEFS_HOST_IP);
            log_err("Is that network really a GlideFS hotspot (and not a same-named one)?");
            return 1;
        }
    }
    return mount_and_record(name, GLIDEFS_HOST_IP, mountpoint);
}

int client_connect_mesh(const char *name, const char *host, const char *mountpoint) {
    if (!valid_share_name(name)) { log_err("Invalid share name '%s'.", name); return 1; }
    if (!valid_host_token(host)) { log_err("'%s' is not a valid IPv4 address or host name.", host); return 1; }
    if (!deps_have_binary("mount.cifs")) {
        log_err("mount.cifs not found. Install cifs-utils (see 'glidefsctl deps --client').");
        return 1;
    }

    log_info("Waiting for host %s to respond...", host);
    if (!host_reachable(host, 8, 2)) {
        log_err("Can't reach %s.", host);
        log_err("For a Tailscale address: both machines must be on the same tailnet ('tailscale status')");
        log_err("and the host must still be sharing.");
        return 1;
    }
    return mount_and_record(name, host, mountpoint);
}

int client_disconnect(const char *name, const char *mountpoint, int lazy) {
    if (!valid_share_name(name)) { log_err("Invalid share name '%s'.", name); return 1; }

    char mp[512];
    int was_default = 0;
    if (mountpoint && *mountpoint) {
        snprintf(mp, sizeof(mp), "%s", mountpoint);
    } else if (lookup_mount(name, mp, sizeof(mp)) != 0) {
        log_err("No recorded mount for '%s'. Pass -m <mountpoint> explicitly.", name);
        return 1;
    } else {
        char home[256], dflt[512];
        client_home_dir(home, sizeof(home));
        snprintf(dflt, sizeof(dflt), "%s/GlideFS/%s", home, name);
        was_default = (strcmp(dflt, mp) == 0);
    }

    char qmp[1100];
    if (shell_quote(mp, qmp, sizeof(qmp)) != 0) { log_err("Path too long."); return 1; }

    if (!is_mountpoint(mp)) {
        log_info("%s is not mounted any more - cleaning up the record.", mp);
    } else {
        log_info("Unmounting %s...", mp);
        if (run_cmd("umount %s%s", lazy ? "-l " : "", qmp) != 0) {
            log_err("Unmount failed (is something using it?). Close programs in that folder, or use");
            log_err("  glidefsctl disconnect %s -f     (lazy unmount, for a host that went away)", name);
            return 1;
        }
    }

    update_mounts(name, NULL);
    if (was_default) rmdir(mp);      /* only succeeds if empty */
    log_ok("Disconnected '%s'", name);
    return 0;
}
