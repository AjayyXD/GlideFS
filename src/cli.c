#include "common.h"
#include "cli.h"
#include "state.h"
#include "hotspot.h"
#include "share.h"
#include "dashboard.h"
#include "client.h"
#include "deps.h"
#include "network.h"

#include <sys/stat.h>
#include <sys/types.h>
#include <signal.h>
#include <getopt.h>
#include <limits.h>
#include <fcntl.h>

void print_version(void) {
    printf("glidefsctl v%s\n", GLIDEFS_VERSION);
}

void print_help(const char *argv0) {
    printf("\nGlideFS - zero-configuration shared folder over a WiFi hotspot and/or Tailscale\n\n");
    printf("Usage: sudo %s <command> [options]\n\n", argv0);
    printf("Host commands:\n");
    printf("  init                           Create local GlideFS state\n");
    printf("  share <path> -n <name>         Share <path> as <name>\n");
    printf("        [-s <ssid>] [-p <password>]   hotspot name / WPA2 password (password auto-generated if omitted)\n");
    printf("        [-k <authkey>]                also reachable over Tailscale (logs in with this key if needed)\n");
    printf("        [-M | --mesh-only]            NO hotspot: host over Tailscale only (uses your existing\n");
    printf("                                      Tailscale session, or -k to log in)\n");
    printf("        [-d]                          debug: keep hostapd/dnsmasq output\n");
    printf("  unshare                        Stop the share and everything GlideFS started for it\n");
    printf("  status                         Show the current share\n\n");
    printf("Client commands:\n");
    printf("  connect <name> -p <password> [-s <ssid>]   Join the hotspot and mount the share\n");
    printf("  connect <name> -t <host>                   Mount over Tailscale (or any reachable IPv4/DNS host)\n");
    printf("  connect <name> -p <pw> -s <ssid> -t <host> Try the hotspot, fall back to <host> if unreachable\n");
    printf("        [-m <mountpoint>]   where to mount (default ~/GlideFS/<name>)\n");
    printf("        [-k <authkey>]      log this machine in to Tailscale first (with -t)\n");
    printf("  disconnect <name> [-m <mountpoint>] [-f]   Unmount (-f = lazy unmount for a vanished host)\n\n");
    printf("Other:\n");
    printf("  deps [--host|--client|--mesh-host] [--with-mesh] [--install]\n");
    printf("                                 Check / install runtime dependencies\n");
    printf("  --help, --version\n\n");
    printf("Examples:\n");
    printf("  sudo %s share ~/Projects -n team -s TeamNet -p sharedsecret\n", argv0);
    printf("  sudo %s share ~/Projects -n team -s TeamNet -p sharedsecret -k tskey-auth-...\n", argv0);
    printf("  sudo %s share ~/Projects -n team --mesh-only\n", argv0);
    printf("  sudo %s connect team -s TeamNet -p sharedsecret\n", argv0);
    printf("  sudo %s connect team -t 100.64.1.7\n", argv0);
    printf("  sudo %s unshare\n\n", argv0);
}

/* ------------------------------------------------------------------ */
/* helpers                                                              */
/* ------------------------------------------------------------------ */

static int process_alive_as(int pid, const char *comm) { return pid_comm_is(pid, comm); }

static int share_is_live(const GlideState *st) {
    return process_alive_as(st->smbd_pid, "smbd") || process_alive_as(st->dashboard_pid, "glidefsctl");
}

/* Stops everything a share started, in a safe order. Each step only
 * acts on things that are verifiably ours / still running. */
static void teardown_share(const GlideState *st) {
    if (st->dashboard_pid > 0) {
        dashboard_stop(st->dashboard_pid);
        log_info("Stopped dashboard");
    }
    if (st->smbd_pid > 0) {
        share_stop_smbd(st->smbd_pid);
        log_info("Stopped Samba share '%s'", st->share_name);
    }
    if (strlen(st->iface) > 0) {          /* a hotspot was started (not mesh-only) */
        hotspot_stop();
    }
    if (st->ts_owned) {                   /* only leave a tailnet we joined ourselves */
        tailscale_down();
        log_info("Left the tailnet");
    }
    run_cmd_silent("rm -f %s", GLIDEFS_SMB_CONF);
    state_clear();
}

static void gen_password(char *out, size_t len) {
    /* no look-alike characters (0/O, 1/l/I) - people type these by hand */
    static const char charset[] = "abcdefghjkmnpqrstuvwxyzABCDEFGHJKMNPQRSTUVWXYZ23456789";
    if (util_random_string(out, len, charset) != 0) {
        log_err("Could not read secure random data (/dev/urandom).");
        out[0] = '\0';
    }
}

/* ------------------------------------------------------------------ */
/* init                                                                 */
/* ------------------------------------------------------------------ */

int cmd_init(int argc, char *argv[]) {
    (void)argc; (void)argv;
    char home[256];
    client_home_dir(home, sizeof(home));

    char dir[300];
    snprintf(dir, sizeof(dir), CLIENT_STATE_DIR_FMT, home);
    ensure_dir(dir);

    char idfile[340];
    snprintf(idfile, sizeof(idfile), "%s/id", dir);

    FILE *f = fopen(idfile, "r");
    if (f) {
        char id[64];
        if (fgets(id, sizeof(id), f)) {
            chomp(id);
            log_ok("GlideFS already initialized (node id: %s)", id);
        }
        fclose(f);
        return 0;
    }

    char hostname[64] = "node";
    gethostname(hostname, sizeof(hostname) - 1);
    hostname[sizeof(hostname) - 1] = '\0';
    char suffix[5];
    if (util_random_string(suffix, 4, "0123456789abcdef") != 0) snprintf(suffix, sizeof(suffix), "0000");
    char id[80];
    snprintf(id, sizeof(id), "%s-%s", hostname, suffix);

    f = fopen(idfile, "w");
    if (f) { fprintf(f, "%s\n", id); fclose(f); }
    log_ok("GlideFS initialized. Node id: %s", id);
    log_info("Next: 'glidefsctl share <path> -n <name>' to host a folder,");
    log_info("or 'glidefsctl connect <name> ...' to join one.");
    return 0;
}

/* ------------------------------------------------------------------ */
/* share                                                                */
/* ------------------------------------------------------------------ */

static const struct option share_opts[] = {
    { "mesh-only", no_argument, NULL, 'M' },
    { NULL, 0, NULL, 0 }
};

int cmd_share(int argc, char *argv[]) {
    if (argc < 3 || argv[2][0] == '-') {
        log_err("Usage: %s share <path> -n <name> [-s <ssid>] [-p <password>] [-k <authkey>] [-M] [-d]", argv[0]);
        return 1;
    }

    const char *path_arg = argv[2];
    const char *authkey = NULL;
    char name[128] = "", ssid[64] = "", password[64] = "";
    int debug_mode = 0, mesh_only = 0, ssid_given = 0, pass_given = 0;

    optind = 3;
    int opt;
    while ((opt = getopt_long(argc, argv, "n:s:p:k:dM", share_opts, NULL)) != -1) {
        switch (opt) {
            case 'n': snprintf(name, sizeof(name), "%s", optarg); break;
            case 's': snprintf(ssid, sizeof(ssid), "%s", optarg); ssid_given = 1; break;
            case 'p': snprintf(password, sizeof(password), "%s", optarg); pass_given = 1; break;
            case 'k': authkey = optarg; break;
            case 'd': debug_mode = 1; break;
            case 'M': mesh_only = 1; break;
            default:  log_err("Unknown option. See --help."); return 1;
        }
    }

    /* ---- validate everything before touching the system ---- */
    if (strlen(name) == 0) { log_err("Missing required -n <name>"); return 1; }
    if (!valid_share_name(name)) {
        log_err("Invalid share name '%s': use 1-64 letters, digits, '.', '_' or '-' (and not 'global'/'homes'/'printers').", name);
        return 1;
    }

    char real_path[PATH_MAX];
    if (!realpath(path_arg, real_path)) { log_err("Path '%s' does not exist", path_arg); return 1; }
    struct stat sbuf;
    if (stat(real_path, &sbuf) != 0 || !S_ISDIR(sbuf.st_mode)) { log_err("'%s' is not a directory", real_path); return 1; }
    if (!valid_path_for_conf(real_path)) { log_err("Path contains control characters, which can't be shared."); return 1; }

    int generated_password = 0;
    if (mesh_only) {
        if (ssid_given || pass_given)
            log_warn("-s/-p are ignored with --mesh-only (there is no hotspot to name or protect).");
        ssid[0] = '\0';
        password[0] = '\0';
    } else {
        if (strlen(ssid) == 0) snprintf(ssid, sizeof(ssid), "GlideFS-%s", name);
        if (!valid_ssid(ssid)) { log_err("SSID must be 1-32 printable ASCII characters."); return 1; }
        if (strlen(password) == 0) {
            gen_password(password, 12);
            if (strlen(password) == 0) return 1;
            generated_password = 1;
        }
        if (!valid_wifi_password(password)) {
            log_err("Password must be 8-63 printable ASCII characters (WPA2 passphrase rules).");
            return 1;
        }
    }

    require_root(argv[0]);

    /* ---- leftover state from an earlier run ---- */
    GlideState existing;
    if (state_read(&existing) == 0 && strlen(existing.share_name) > 0) {
        if (share_is_live(&existing)) {
            log_err("A share ('%s') is already active. Run 'unshare' first.", existing.share_name);
            return 1;
        }
        log_warn("Found leftover state from a share that is no longer running ('%s') - cleaning up.", existing.share_name);
        teardown_share(&existing);
    }

    /* ---- dependencies ---- */
    if (mesh_only) {
        if (deps_check_mesh_host(0) > 0) {
            log_err("Missing dependencies for mesh-only hosting. Run 'glidefsctl deps --mesh-host'.");
            return 1;
        }
    } else {
        if (deps_check(DEP_ROLE_HOST, 0) > 0) {
            log_err("Missing host dependencies. Run 'glidefsctl deps --host' for details");
            log_err("(or 'sudo glidefsctl deps --install' to install them automatically).");
            return 1;
        }
        if (authkey && !tailscale_available()) {
            log_err("-k needs the 'tailscale' CLI, which isn't installed (see 'glidefsctl deps --with-mesh').");
            return 1;
        }
    }

    GlideState st;
    memset(&st, 0, sizeof(st));
    snprintf(st.share_name, sizeof(st.share_name), "%s", name);
    snprintf(st.share_path, sizeof(st.share_path), "%s", real_path);
    st.mesh_only = mesh_only;

    char ts_hostname[160];
    snprintf(ts_hostname, sizeof(ts_hostname), "glidefs-%s", name);

    /* ---- mesh-only: the tailnet is the ONLY transport, so it comes first and is fatal ---- */
    if (mesh_only) {
        int owned = 0;
        if (tailscale_up(authkey, ts_hostname, &owned) != 0) return 1;
        st.ts_owned = owned;
        if (tailscale_self_ip(st.ts_ip) != 0 || strlen(st.ts_ip) == 0) {
            log_err("Tailscale is up but has no IPv4 address yet - check 'tailscale status'.");
            if (owned) tailscale_down();
            return 1;
        }
    } else {
        /* ---- hotspot ---- */
        if (hotspot_start(ssid, password, debug_mode) != 0) return 1;

        for (int i = 0; i < 5; i++) {
            if (hotspot_get_iface(st.iface, sizeof(st.iface)) == 0) break;
            usleep(300000);
        }
        if (strlen(st.iface) == 0) {
            log_err("Could not determine the hotspot interface after starting it.");
            hotspot_stop();
            return 1;
        }
        snprintf(st.ssid, sizeof(st.ssid), "%s", ssid);
    }

    /* ---- samba + dashboard ---- */
    if (share_write_conf(name, real_path, !mesh_only) != 0) {
        log_err("Failed to write the Samba configuration.");
        goto fail;
    }
    st.smbd_pid = share_start_smbd();
    if (st.smbd_pid <= 0) { st.smbd_pid = 0; goto fail; }
    log_ok("Samba share '%s' active (pid %d)", name, st.smbd_pid);

    st.dashboard_pid = dashboard_start();
    if (st.dashboard_pid <= 0) {
        log_warn("Dashboard failed to start (see above) - the share itself is fine.");
        st.dashboard_pid = 0;
    }

    /* ---- hotspot + optional mesh: additive, so failure only costs the mesh ---- */
    if (!mesh_only && authkey) {
        int owned = 0;
        if (tailscale_up(authkey, ts_hostname, &owned) != 0) {
            log_warn("Tailscale setup failed - continuing with the hotspot only.");
        } else if (tailscale_self_ip(st.ts_ip) != 0) {
            log_warn("Tailscale is up but has no IPv4 address yet - check 'tailscale status'.");
            st.ts_ip[0] = '\0';
            if (owned) tailscale_down();
        } else {
            st.ts_owned = owned;
            log_ok("Tailscale mesh active (mesh IP: %s)", st.ts_ip);
        }
    }

    if (state_write(&st) != 0)
        log_warn("Could not write %s - 'status' and 'unshare' won't work; stop things manually.", GLIDEFS_STATE_FILE);

    /* ---- summary ---- */
    const char *dash_host = mesh_only ? st.ts_ip : GLIDEFS_HOST_IP;
    printf("\n");
    log_ok("GlideFS is live%s.", mesh_only ? " (mesh-only)" : "");
    if (!mesh_only) {
        printf("    SSID       : %s\n", ssid);
        printf("    Password   : %s%s\n", password,
               generated_password ? "   (auto-generated - share this with collaborators)" : "");
    }
    printf("    Share      : %s  ->  %s\n", name, real_path);
    if (st.dashboard_pid > 0) printf("    Dashboard  : http://%s:%d\n", dash_host, GLIDEFS_DASH_PORT);
    if (strlen(st.ts_ip) > 0)
        printf("    Mesh IP    : %s (Tailscale%s)\n", st.ts_ip, st.ts_owned ? "" : ", existing session");

    /* printed commands are meant to be pasted into a shell: quote properly */
    char qssid[256] = "", qpass[512] = "";
    if (!mesh_only && (shell_quote(ssid, qssid, sizeof(qssid)) != 0 ||
                       shell_quote(password, qpass, sizeof(qpass)) != 0)) {
        qssid[0] = qpass[0] = '\0';
    }
    if (!mesh_only) {
        printf("\nOn a device joining the hotspot:\n");
        printf("    sudo glidefsctl connect %s -s %s -p %s\n", name, qssid, qpass);
    }
    if (strlen(st.ts_ip) > 0) {
        printf("\nOn a device on your tailnet:\n");
        printf("    sudo glidefsctl connect %s -t %s\n", name, st.ts_ip);
        if (!mesh_only)
            printf("\n(Add -s %s -p <password> too and it tries the hotspot first,\n"
                   " falling back to the mesh address if the hotspot is out of range.)\n", qssid);
    }
    printf("\n");
    return 0;

fail:
    /* roll back whatever this invocation started */
    if (st.smbd_pid > 0) share_stop_smbd(st.smbd_pid);
    if (strlen(st.iface) > 0) hotspot_stop();
    if (st.ts_owned) tailscale_down();
    run_cmd_silent("rm -f %s", GLIDEFS_SMB_CONF);
    return 1;
}

/* ------------------------------------------------------------------ */
/* unshare / status                                                     */
/* ------------------------------------------------------------------ */

int cmd_unshare(int argc, char *argv[]) {
    (void)argc;
    require_root(argv[0]);

    GlideState st;
    if (state_read(&st) != 0 || strlen(st.share_name) == 0) {
        log_err("No active GlideFS share found.");
        return 1;
    }
    teardown_share(&st);
    log_ok("GlideFS share fully torn down.");
    return 0;
}

int cmd_status(int argc, char *argv[]) {
    (void)argc; (void)argv;
    GlideState st;
    if (state_read(&st) != 0 || strlen(st.share_name) == 0) {
        printf("No active GlideFS share.\n");
        return 0;
    }

    int smbd_alive = process_alive_as(st.smbd_pid, "smbd");
    int dash_alive = process_alive_as(st.dashboard_pid, "glidefsctl");
    int has_mesh = strlen(st.ts_ip) > 0;
    const char *host = strlen(st.iface) > 0 ? GLIDEFS_HOST_IP : st.ts_ip;

    printf("GlideFS share: %s\n", st.share_name);
    printf("  Path       : %s\n", st.share_path);
    printf("  Mode       : %s\n", st.mesh_only ? "mesh-only (Tailscale)" : (has_mesh ? "hotspot + Tailscale mesh" : "hotspot"));
    if (strlen(st.iface) > 0) {
        printf("  SSID       : %s\n", st.ssid);
        printf("  Interface  : %s\n", st.iface);
    }
    if (has_mesh)
        printf("  Mesh IP    : %s (%s)\n", st.ts_ip, st.ts_owned ? "brought up by GlideFS" : "existing Tailscale session");
    printf("  Samba      : %s (pid %d)\n", smbd_alive ? "running" : "NOT running", st.smbd_pid);
    printf("  Dashboard  : %s", dash_alive ? "running" : "NOT running");
    if (strlen(host) > 0) printf(" -> http://%s:%d", host, GLIDEFS_DASH_PORT);
    printf("\n");
    if (!smbd_alive)
        printf("\n  Samba is not running - the share is down. Run 'sudo glidefsctl unshare' to clean up.\n");
    return 0;
}

/* ------------------------------------------------------------------ */
/* connect / disconnect                                                 */
/* ------------------------------------------------------------------ */

int cmd_connect(int argc, char *argv[]) {
    if (argc < 3 || argv[2][0] == '-') {
        log_err("Usage: %s connect <name> -p <password> [-s <ssid>] [-m <mountpoint>]", argv[0]);
        log_err("   or: %s connect <name> -t <host> [-k <authkey>] [-m <mountpoint>]", argv[0]);
        return 1;
    }
    const char *name = argv[2];
    char ssid[64] = "", password[64] = "", mountpoint[512] = "", target[256] = "";
    const char *authkey = NULL;
    int ssid_given = 0;

    optind = 3;
    int opt;
    while ((opt = getopt(argc, argv, "s:p:m:t:k:")) != -1) {
        switch (opt) {
            case 's': snprintf(ssid, sizeof(ssid), "%s", optarg); ssid_given = 1; break;
            case 'p': snprintf(password, sizeof(password), "%s", optarg); break;
            case 'm': snprintf(mountpoint, sizeof(mountpoint), "%s", optarg); break;
            case 't': snprintf(target, sizeof(target), "%s", optarg); break;
            case 'k': authkey = optarg; break;
            default:  log_err("Unknown option. See --help."); return 1;
        }
    }

    if (!valid_share_name(name)) { log_err("Invalid share name '%s'.", name); return 1; }
    if (strlen(target) > 0 && !valid_host_token(target)) {
        log_err("-t expects an IPv4 address or host name, got '%s'.", target);
        return 1;
    }
    if (authkey && strlen(target) == 0) {
        log_err("-k only makes sense together with -t <host> (it logs this machine in to Tailscale).");
        return 1;
    }

    /* The hotspot is attempted when an SSID was named, or when there is
     * no other way in. `-t` alone means: skip WiFi, go straight over
     * the given address. */
    int try_lan = ssid_given || strlen(target) == 0;
    if (try_lan) {
        if (strlen(ssid) == 0) snprintf(ssid, sizeof(ssid), "GlideFS-%s", name);
        if (strlen(password) == 0) { log_err("Missing required -p <password> (the hotspot's WiFi password)"); return 1; }
        if (!valid_ssid(ssid))     { log_err("SSID must be 1-32 printable ASCII characters."); return 1; }
        if (!valid_wifi_password(password)) {
            log_err("Password must be 8-63 printable ASCII characters.");
            return 1;
        }
    }

    require_root(argv[0]);

    if (authkey && !tailscale_available()) {
        log_err("-k needs the 'tailscale' CLI, which isn't installed (see 'glidefsctl deps --with-mesh').");
        return 1;
    }

    if (try_lan) {
        if (client_connect(name, ssid, password, mountpoint) == 0) return 0;
        if (strlen(target) == 0) return 1;
        log_info("Hotspot path failed - falling back to %s ...", target);
    }

    if (authkey) {
        int owned = 0;
        if (tailscale_up(authkey, NULL, &owned) != 0) {
            log_err("Could not join the tailnet.");
            return 1;
        }
    }
    return client_connect_mesh(name, target, mountpoint);
}

int cmd_disconnect(int argc, char *argv[]) {
    if (argc < 3 || argv[2][0] == '-') {
        log_err("Usage: %s disconnect <name> [-m <mountpoint>] [-f]", argv[0]);
        return 1;
    }
    const char *name = argv[2];
    char mountpoint[512] = "";
    int lazy = 0;

    optind = 3;
    int opt;
    while ((opt = getopt(argc, argv, "m:f")) != -1) {
        switch (opt) {
            case 'm': snprintf(mountpoint, sizeof(mountpoint), "%s", optarg); break;
            case 'f': lazy = 1; break;
            default:  log_err("Unknown option. See --help."); return 1;
        }
    }
    if (!valid_share_name(name)) { log_err("Invalid share name '%s'.", name); return 1; }

    require_root(argv[0]);
    return client_disconnect(name, mountpoint, lazy);
}

/* ------------------------------------------------------------------ */
/* deps                                                                 */
/* ------------------------------------------------------------------ */

int cmd_deps(int argc, char *argv[]) {
    DepRole role = DEP_ROLE_BOTH;
    int do_install = 0, mesh_host = 0;

    for (int i = 2; i < argc; i++) {
        if      (strcmp(argv[i], "--install") == 0)   do_install = 1;
        else if (strcmp(argv[i], "--host") == 0)      role = DEP_ROLE_HOST;
        else if (strcmp(argv[i], "--client") == 0)    role = DEP_ROLE_CLIENT;
        else if (strcmp(argv[i], "--mesh-host") == 0) mesh_host = 1;
        else if (strcmp(argv[i], "--with-mesh") == 0) deps_include_optional(1);
        else { log_err("Unknown option '%s' for deps.", argv[i]); return 1; }
    }

    if (mesh_host) return deps_check_mesh_host(1) > 0 ? 1 : 0;

    if (do_install) {
        require_root(argv[0]);
        return deps_install(role);
    }
    return deps_check(role, 1) > 0 ? 1 : 0;
}
