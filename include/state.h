#ifndef GLIDEFS_STATE_H
#define GLIDEFS_STATE_H

/* Host-side state, persisted at /run/glidefs/glidefs.state (mode 0644,
 * so `glidefsctl status` works unprivileged). It deliberately contains
 * NO secrets: the WiFi password is shown once at share time and never
 * written to disk by GlideFS. */
typedef struct {
    char share_name[128];
    char share_path[4096];
    char ssid[64];        /* empty in mesh-only mode */
    char iface[32];       /* hotspot interface; empty in mesh-only mode */
    char ts_ip[64];       /* Tailscale IPv4; empty if the mesh isn't in use */
    int  mesh_only;       /* 1 = hosted over Tailscale only, no hotspot */
    int  ts_owned;        /* 1 = GlideFS brought Tailscale up (so unshare takes it down) */
    int  smbd_pid;
    int  dashboard_pid;
} GlideState;

/* write host state; returns 0 on success */
int state_write(const GlideState *st);

/* read host state; returns 0 on success, 1 if not found */
int state_read(GlideState *st);

/* remove state file */
void state_clear(void);

#endif
