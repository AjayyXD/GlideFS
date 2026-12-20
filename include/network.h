#ifndef GLIDEFS_NETWORK_H
#define GLIDEFS_NETWORK_H

#include <stddef.h>

#define TS_IP_MAXLEN 64

/*
 * Tailscale mesh transport.
 *
 * Design: smbd listens on every interface (see share.c), restricted by
 * `hosts allow` to the hotspot subnet and the tailnet. So once Tailscale
 * is up the share is reachable on the mesh with NO smbd restart and no
 * interruption to hotspot clients. A share can also run mesh-only (no
 * hotspot at all). Choosing between LAN and mesh is a client decision
 * made at connect time (see client.c / cmd_connect).
 */

/* 1 if the `tailscale` CLI is on $PATH. */
int tailscale_available(void);

/* 1 if this node is connected to a tailnet right now; if so and
 * out_ip != NULL, writes its IPv4 there. */
int tailscale_is_up(char out_ip[TS_IP_MAXLEN]);

/* Makes sure this node is on the tailnet.
 *  - already connected  -> uses the existing session, *brought_up = 0
 *  - not connected      -> starts tailscaled if needed and logs in with
 *                          authkey (required in this case), *brought_up = 1
 * hostname may be NULL. Returns 0 on success. */
int tailscale_up(const char *authkey, const char *hostname, int *brought_up);

/* Disconnects from the tailnet (`tailscale down`). Leaves tailscaled
 * itself running. Only call this if GlideFS brought the node up. */
int tailscale_down(void);

/* This node's tailnet IPv4. Returns 0 on success. */
int tailscale_self_ip(char out_ip[TS_IP_MAXLEN]);

#endif
