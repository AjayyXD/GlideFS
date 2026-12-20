#ifndef GLIDEFS_DASHBOARD_H
#define GLIDEFS_DASHBOARD_H

/* Bind the dashboard's TCP port (so a port clash is reported right
 * here, not silently later), then fork a detached child that serves
 * it. Returns the child pid, or -1 on failure (reason logged). */
int dashboard_start(void);

/* Stop a dashboard we started. Refuses to signal a recycled pid. */
int dashboard_stop(int pid);

#endif
