#include "common.h"
#include "state.h"
#include <sys/stat.h>

int state_write(const GlideState *st) {
    ensure_dir(GLIDEFS_RUN_DIR);

    /* write to a temp file and rename so readers (the dashboard polls
     * this every 2s) never observe a half-written file */
    char tmp[sizeof(GLIDEFS_STATE_FILE) + 8];
    snprintf(tmp, sizeof(tmp), "%s.tmp", GLIDEFS_STATE_FILE);

    FILE *f = fopen(tmp, "w");
    if (!f) return 1;
    fprintf(f, "SHARE_NAME=%s\n", st->share_name);
    fprintf(f, "SHARE_PATH=%s\n", st->share_path);
    fprintf(f, "SSID=%s\n", st->ssid);
    fprintf(f, "IFACE=%s\n", st->iface);
    fprintf(f, "TS_IP=%s\n", st->ts_ip);
    fprintf(f, "MESH_ONLY=%d\n", st->mesh_only);
    fprintf(f, "TS_OWNED=%d\n", st->ts_owned);
    fprintf(f, "SMBD_PID=%d\n", st->smbd_pid);
    fprintf(f, "DASHBOARD_PID=%d\n", st->dashboard_pid);
    if (fclose(f) != 0) { remove(tmp); return 1; }

    chmod(tmp, 0644);
    if (rename(tmp, GLIDEFS_STATE_FILE) != 0) { remove(tmp); return 1; }
    return 0;
}

static void parse_kv(char *line, GlideState *st) {
    char *eq = strchr(line, '=');
    if (!eq) return;
    *eq = '\0';
    char *key = line;
    char *val = eq + 1;
    chomp(val);

    if      (strcmp(key, "SHARE_NAME") == 0)    snprintf(st->share_name, sizeof(st->share_name), "%s", val);
    else if (strcmp(key, "SHARE_PATH") == 0)    snprintf(st->share_path, sizeof(st->share_path), "%s", val);
    else if (strcmp(key, "SSID") == 0)          snprintf(st->ssid, sizeof(st->ssid), "%s", val);
    else if (strcmp(key, "IFACE") == 0)         snprintf(st->iface, sizeof(st->iface), "%s", val);
    else if (strcmp(key, "TS_IP") == 0)         snprintf(st->ts_ip, sizeof(st->ts_ip), "%s", val);
    else if (strcmp(key, "MESH_ONLY") == 0)     st->mesh_only = atoi(val);
    else if (strcmp(key, "TS_OWNED") == 0)      st->ts_owned = atoi(val);
    else if (strcmp(key, "SMBD_PID") == 0)      st->smbd_pid = atoi(val);
    else if (strcmp(key, "DASHBOARD_PID") == 0) st->dashboard_pid = atoi(val);
    /* unknown keys (e.g. from older versions) are ignored */
}

int state_read(GlideState *st) {
    memset(st, 0, sizeof(*st));
    FILE *f = fopen(GLIDEFS_STATE_FILE, "r");
    if (!f) return 1;
    char line[4352];   /* fits a 4096-byte share path + key */
    while (fgets(line, sizeof(line), f)) parse_kv(line, st);
    fclose(f);
    return 0;
}

void state_clear(void) {
    remove(GLIDEFS_STATE_FILE);
}
