#ifndef GLIDEFS_SHARE_H
#define GLIDEFS_SHARE_H

/* Generate /run/glidefs/smb.conf exposing `path` as `name`.
 * File operations are mapped to the invoking (sudo) user so guests
 * create files the host user actually owns. Access is limited by
 * `hosts allow` to loopback, the tailnet, and (if with_hotspot) the
 * hotspot subnet - so a Samba share that is guest-writable can NOT be
 * reached from whatever network the host's uplink is on.
 * Returns 0 on success. */
int share_write_conf(const char *name, const char *path, int with_hotspot);

/* 0 if TCP port 445 is free, 1 if something (usually the distro's own
 * smb/smbd service) is already listening. */
int share_port_in_use(void);

/* Validate the generated config with testparm (when installed), launch
 * smbd detached from the terminal, and wait until it accepts
 * connections. Returns the smbd pid, or -1 (an explanation has been
 * logged). */
int share_start_smbd(void);

/* Stop the smbd we started: SIGTERM, wait, then SIGKILL. Refuses to
 * signal a pid that is no longer an smbd. */
int share_stop_smbd(int pid);

#endif
