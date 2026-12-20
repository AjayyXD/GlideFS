#ifndef GLIDEFS_DEPS_H
#define GLIDEFS_DEPS_H

typedef enum {
    DEP_ROLE_HOST,     /* hosting with a hotspot */
    DEP_ROLE_CLIENT,   /* connecting to a share */
    DEP_ROLE_BOTH
} DepRole;

/* Prints (if verbose) a report of missing runtime dependencies for the
 * role. Returns how many are missing (0 = all present). Optional
 * dependencies (tailscale) are listed but only counted when
 * deps_include_optional(1) was called. */
int deps_check(DepRole role, int verbose);

/* Detects the package manager and installs whatever is missing for the
 * role. Needs root. Returns 0 only if everything ended up installed
 * (e.g. 1 if tailscale still needs its own repo). */
int deps_install(DepRole role);

/* Narrow check for hosting in mesh-only mode (no hotspot): just smbd +
 * tailscale, none of the hotspot tooling DEP_ROLE_HOST also demands.
 * Returns how many are missing. */
int deps_check_mesh_host(int verbose);

/* Treat optional dependencies (tailscale) as required for check/install. */
void deps_include_optional(int on);

/* 1 if `bin` is on $PATH. */
int deps_have_binary(const char *bin);

#endif
