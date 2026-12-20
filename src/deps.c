#include "common.h"
#include "deps.h"

typedef struct {
    const char *bin;      /* binary we actually need on $PATH */
    const char *apt;      /* package names; NULL = not in the distro's default repos */
    const char *pacman;
    const char *dnf;
    const char *zypper;
    const char *apk;
    DepRole role;
    const char *used_for;
    int optional;         /* only needed for the Tailscale mesh features */
} Dep;

static const Dep DEPS[] = {
    { "hostapd",    "hostapd",         "hostapd",        "hostapd",        "hostapd",        "hostapd",        DEP_ROLE_HOST,   "broadcasting the access point", 0 },
    { "dnsmasq",    "dnsmasq",         "dnsmasq",        "dnsmasq",        "dnsmasq",        "dnsmasq",        DEP_ROLE_HOST,   "DHCP for connected devices", 0 },
    { "nft",        "nftables",        "nftables",       "nftables",       "nftables",       "nftables",       DEP_ROLE_HOST,   "NAT / firewall rules", 0 },
    { "ip",         "iproute2",        "iproute2",       "iproute",        "iproute2",       "iproute2",       DEP_ROLE_HOST,   "interface & routing setup", 0 },
    { "iw",         "iw",              "iw",             "iw",             "iw",             "iw",             DEP_ROLE_HOST,   "WiFi band/region detection", 0 },
    { "rfkill",     "rfkill",          "rfkill",         "rfkill",         "rfkill",         "rfkill",         DEP_ROLE_HOST,   "unblocking the WiFi radio", 0 },
    { "smbd",       "samba",           "samba",          "samba",          "samba",          "samba",          DEP_ROLE_HOST,   "serving the shared folder", 0 },
    { "mount.cifs", "cifs-utils",      "cifs-utils",     "cifs-utils",     "cifs-utils",     "cifs-utils",     DEP_ROLE_CLIENT, "mounting the remote share", 0 },
    { "nmcli",      "network-manager", "networkmanager", "NetworkManager", "NetworkManager", "networkmanager", DEP_ROLE_CLIENT, "joining the hotspot automatically", 0 },
    { "ping",       "iputils-ping",    "iputils",        "iputils",        "iputils",        "iputils",        DEP_ROLE_CLIENT, "checking the host is reachable", 0 },
    /* Tailscale isn't in the default apt/dnf/zypper repos on most distros,
     * and plain hotspot hosting doesn't need it: optional. */
    { "tailscale",  NULL,              "tailscale",      NULL,             NULL,             "tailscale",      DEP_ROLE_BOTH,   "mesh transport (share -k / -M, connect -t)", 1 },
};
#define DEPS_COUNT ((int)(sizeof(DEPS) / sizeof(DEPS[0])))
#define MAX_MISSING 32

static int g_include_optional = 0;
void deps_include_optional(int on) { g_include_optional = on; }

/* optional deps only count (as missing / to install) when asked for */
static int dep_counts(const Dep *d) { return !d->optional || g_include_optional; }

typedef enum { PM_NONE, PM_APT, PM_PACMAN, PM_DNF, PM_ZYPPER, PM_APK } PkgMgr;

int deps_have_binary(const char *bin) {
    char probe[160];
    snprintf(probe, sizeof(probe), "command -v %s > /dev/null 2>&1", bin);
    return system(probe) == 0;
}

static PkgMgr detect_pkg_mgr(void) {
    if (deps_have_binary("apt-get")) return PM_APT;
    if (deps_have_binary("pacman"))  return PM_PACMAN;
    if (deps_have_binary("dnf"))     return PM_DNF;
    if (deps_have_binary("zypper"))  return PM_ZYPPER;
    if (deps_have_binary("apk"))     return PM_APK;
    return PM_NONE;
}

static const char *pkg_mgr_name(PkgMgr pm) {
    switch (pm) {
        case PM_APT: return "apt";
        case PM_PACMAN: return "pacman";
        case PM_DNF: return "dnf";
        case PM_ZYPPER: return "zypper";
        case PM_APK: return "apk";
        default: return "unknown";
    }
}

/* may return NULL: "no package for this manager" */
static const char *pkg_name_for(const Dep *d, PkgMgr pm) {
    switch (pm) {
        case PM_APT:    return d->apt;
        case PM_PACMAN: return d->pacman;
        case PM_DNF:    return d->dnf;
        case PM_ZYPPER: return d->zypper;
        case PM_APK:    return d->apk;
        default:        return d->apt;
    }
}

static const char *install_prefix(PkgMgr pm, int as_root) {
    switch (pm) {
        case PM_APT:    return as_root ? "apt-get install -y"           : "sudo apt-get install -y";
        case PM_PACMAN: return as_root ? "pacman -S --needed --noconfirm" : "sudo pacman -S --needed --noconfirm";
        case PM_DNF:    return as_root ? "dnf install -y"               : "sudo dnf install -y";
        case PM_ZYPPER: return as_root ? "zypper --non-interactive install" : "sudo zypper install -y";
        case PM_APK:    return as_root ? "apk add"                      : "sudo apk add";
        default:        return "";
    }
}

/* A dependency applies to a role if either side is BOTH. */
static int role_matches(DepRole want, DepRole have) {
    if (want == DEP_ROLE_BOTH || have == DEP_ROLE_BOTH) return 1;
    return want == have;
}

static int already_listed(const char *list[], int n, const char *s) {
    for (int i = 0; i < n; i++) if (strcmp(list[i], s) == 0) return 1;
    return 0;
}

static void print_tailscale_hint(void) {
    printf("  tailscale is not in the default repos of this distro; install it with:\n");
    printf("    curl -fsSL https://tailscale.com/install.sh | sh\n");
}

int deps_check(DepRole role, int verbose) {
    PkgMgr pm = detect_pkg_mgr();
    const char *pkgs[MAX_MISSING];     int np = 0;
    const char *manual[MAX_MISSING];   int nm = 0;
    int missing = 0;

    if (verbose)
        printf("Checking GlideFS runtime dependencies (%s)...\n",
               role == DEP_ROLE_HOST ? "host" : role == DEP_ROLE_CLIENT ? "client" : "host + client");

    for (int i = 0; i < DEPS_COUNT; i++) {
        const Dep *d = &DEPS[i];
        if (!role_matches(role, d->role)) continue;
        int present = deps_have_binary(d->bin);
        if (verbose) {
            const char *mark = present ? "ok" : (dep_counts(d) ? "!!" : "--");
            printf("  [%s] %-12s %s%s\n", mark, d->bin, d->used_for,
                   (d->optional && !present && !g_include_optional) ? "  (optional)" : "");
        }
        if (present || !dep_counts(d)) continue;

        missing++;
        const char *pkg = pkg_name_for(d, pm);
        if (pkg) { if (np < MAX_MISSING && !already_listed(pkgs, np, pkg)) pkgs[np++] = pkg; }
        else if (nm < MAX_MISSING) manual[nm++] = d->bin;
    }

    if (!verbose) return missing;

    if (missing == 0) { printf("\nAll required dependencies present.\n"); return 0; }

    printf("\n%d dependenc%s missing.\n", missing, missing == 1 ? "y" : "ies");
    if (pm == PM_NONE) {
        printf("Could not detect your package manager. Install these manually:\n  ");
        for (int i = 0; i < np; i++) printf("%s ", pkgs[i]);
        for (int i = 0; i < nm; i++) printf("%s ", manual[i]);
        printf("\n");
        return missing;
    }
    if (np > 0) {
        printf("Detected package manager: %s\nRun:\n  %s", pkg_mgr_name(pm), install_prefix(pm, 0));
        for (int i = 0; i < np; i++) printf(" %s", pkgs[i]);
        printf("\nOr let GlideFS do it: sudo glidefsctl deps --install\n");
    }
    for (int i = 0; i < nm; i++) {
        if (np > 0 || i > 0) printf("\n");
        if (strcmp(manual[i], "tailscale") == 0) print_tailscale_hint();
        else printf("  %s needs manual installation (no known %s package).\n", manual[i], pkg_mgr_name(pm));
    }
    return missing;
}

int deps_install(DepRole role) {
    if (geteuid() != 0) {
        log_err("Installing dependencies requires root. Re-run with sudo.");
        return 1;
    }
    PkgMgr pm = detect_pkg_mgr();
    if (pm == PM_NONE) {
        log_err("Could not detect a supported package manager (apt/pacman/dnf/zypper/apk).");
        log_err("Install the missing packages manually (see 'glidefsctl deps').");
        return 1;
    }

    const char *pkgs[MAX_MISSING]; int np = 0;
    int manual_needed = 0, missing = 0;

    for (int i = 0; i < DEPS_COUNT; i++) {
        const Dep *d = &DEPS[i];
        if (!role_matches(role, d->role) || !dep_counts(d) || deps_have_binary(d->bin)) continue;
        missing++;
        const char *pkg = pkg_name_for(d, pm);
        if (!pkg) {
            manual_needed = 1;
            if (strcmp(d->bin, "tailscale") == 0) {
                log_info("tailscale isn't in the default %s repos - install it separately:", pkg_mgr_name(pm));
                log_info("  curl -fsSL https://tailscale.com/install.sh | sh");
            } else {
                log_info("%s needs manual installation (no known %s package).", d->bin, pkg_mgr_name(pm));
            }
            continue;
        }
        if (np < MAX_MISSING && !already_listed(pkgs, np, pkg)) pkgs[np++] = pkg;
    }

    if (missing == 0) { log_ok("All dependencies already present."); return 0; }
    if (np == 0) return manual_needed ? 1 : 0;

    char cmd[1024];
    int n = snprintf(cmd, sizeof(cmd), "%s%s", pm == PM_APT ? "apt-get update && " : "", install_prefix(pm, 1));
    for (int i = 0; i < np && n > 0 && (size_t)n < sizeof(cmd); i++)
        n += snprintf(cmd + n, sizeof(cmd) - (size_t)n, " %s", pkgs[i]);
    if (n < 0 || (size_t)n >= sizeof(cmd)) { log_err("install command too long"); return 1; }

    log_info("Running: %s", cmd);
    int rc = system(cmd);
    if (rc != 0) { log_err("Package installation failed."); return 1; }
    log_ok("Dependencies installed.");
    return manual_needed ? 1 : 0;
}

int deps_check_mesh_host(int verbose) {
    static const struct { const char *bin, *what; } need[] = {
        { "smbd",      "serving the shared folder" },
        { "tailscale", "mesh transport" },
    };
    int missing = 0;
    if (verbose) printf("Checking GlideFS mesh-only host dependencies...\n");
    for (size_t i = 0; i < sizeof(need) / sizeof(need[0]); i++) {
        int present = deps_have_binary(need[i].bin);
        if (verbose) printf("  [%s] %-12s %s\n", present ? "ok" : "!!", need[i].bin, need[i].what);
        if (!present) missing++;
    }
    if (verbose) {
        if (missing) printf("\n%d dependenc%s missing. Run 'glidefsctl deps --with-mesh' for install commands.\n",
                            missing, missing == 1 ? "y" : "ies");
        else printf("\nAll mesh-only hosting dependencies present.\n");
    }
    return missing;
}
