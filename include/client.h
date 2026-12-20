#ifndef GLIDEFS_CLIENT_H
#define GLIDEFS_CLIENT_H

#include <stddef.h>

/* Join the host's hotspot (skipped if the host is already reachable,
 * e.g. you joined the WiFi by hand) and mount the share at
 * `mountpoint` (default ~/GlideFS/<name>). Returns 0 on success. */
int client_connect(const char *name, const char *ssid, const char *password,
                   const char *mountpoint);

/* Mount the share over an address you can already reach - a Tailscale
 * IP/MagicDNS name, or any other IPv4/DNS host. No WiFi step.
 * Same mount semantics and bookkeeping as client_connect(). */
int client_connect_mesh(const char *name, const char *host, const char *mountpoint);

/* Unmount a share previously mounted by this tool. lazy != 0 uses
 * `umount -l` (for hung mounts, e.g. after the host went away). */
int client_disconnect(const char *name, const char *mountpoint, int lazy);

/* The invoking (non-root, if run via sudo) user's home directory. */
void client_home_dir(char *out, size_t len);

#endif
