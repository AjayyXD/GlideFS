#include "common.h"
#include "share.h"
#include <sys/stat.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <pwd.h>
#include <grp.h>
#include <signal.h>
#include <errno.h>
#include <fcntl.h>

static void get_invoking_user(char *user, size_t ulen, char *group, size_t glen) {
    const char *sudo_user = getenv("SUDO_USER");
    struct passwd *pw = NULL;

    if (sudo_user && *sudo_user) pw = getpwnam(sudo_user);
    if (!pw) pw = getpwuid(getuid());

    if (pw) {
        snprintf(user, ulen, "%s", pw->pw_name);
        /* the group is looked up by GID in the group database - not the
         * passwd one (the two only coincide when uid == gid) */
        struct group *gr = getgrgid(pw->pw_gid);
        snprintf(group, glen, "%s", gr ? gr->gr_name : pw->pw_name);
    } else {
        snprintf(user, ulen, "nobody");
        snprintf(group, glen, "nogroup");
    }
}

int share_write_conf(const char *name, const char *path, int with_hotspot) {
    if (!valid_share_name(name) || !valid_path_for_conf(path)) return 1;

    ensure_dir(GLIDEFS_RUN_DIR);
    ensure_dir(GLIDEFS_LOG_DIR);
    ensure_dir(GLIDEFS_RUN_DIR "/locks");
    ensure_dir(GLIDEFS_RUN_DIR "/private");
    ensure_dir(GLIDEFS_RUN_DIR "/cache");
    ensure_dir(GLIDEFS_RUN_DIR "/ncalrpc");

    char user[64], group[64];
    get_invoking_user(user, sizeof(user), group, sizeof(group));

    FILE *f = fopen(GLIDEFS_SMB_CONF, "w");
    if (!f) return 1;

    fprintf(f,
        "[global]\n"
        "    workgroup = WORKGROUP\n"
        "    server string = GlideFS Host\n"
        "    netbios name = GLIDEFS\n"
        "    disable netbios = yes\n"
        "    security = user\n"
        "    map to guest = Bad User\n"
        "    guest account = nobody\n"
        "    server role = standalone server\n"
        "    log file = %s/logs/smbd.log\n"
        "    log level = 1\n"
        "    pid directory = %s\n"
        "    lock directory = %s/locks\n"
        "    private dir = %s/private\n"
        "    cache directory = %s/cache\n"
        "    state directory = %s\n"
        "    # smbd refuses to start if its default /run/samba/ncalrpc is missing,\n"
        "    # which is the case when the distro's Samba service hasn't run since boot\n"
        "    ncalrpc dir = %s/ncalrpc\n"
        "    usershare max shares = 0\n"
        "    smb ports = %d\n"
        "    min protocol = SMB2\n"
        "    oplocks = yes\n"
        "    kernel oplocks = yes\n"
        "    level2 oplocks = yes\n"
        "    disable spoolss = yes\n"
        "    load printers = no\n"
        "    printcap name = /dev/null\n"
        "    wide links = no\n"
        "    # Listen on every interface (so adding the Tailscale mesh needs no\n"
        "    # restart) but only ANSWER hotspot / tailnet / local peers. Without\n"
        "    # this a guest-writable share would be open to the host's uplink\n"
        "    # network too.\n"
        "    bind interfaces only = no\n"
        "    hosts allow = 127.0.0.1 ::1 %s%s %s\n"
        "    hosts deny = ALL\n"
        "\n"
        "[%s]\n"
        "    path = %s\n"
        "    comment = Shared via GlideFS\n"
        "    guest ok = yes\n"
        "    read only = no\n"
        "    browseable = yes\n"
        "    oplocks = yes\n"
        "    locking = yes\n"
        "    force user = %s\n"
        "    force group = %s\n"
        "    create mask = 0664\n"
        "    directory mask = 0775\n",
        GLIDEFS_RUN_DIR, GLIDEFS_RUN_DIR, GLIDEFS_RUN_DIR, GLIDEFS_RUN_DIR,
        GLIDEFS_RUN_DIR, GLIDEFS_RUN_DIR, GLIDEFS_RUN_DIR, GLIDEFS_SMB_PORT,
        with_hotspot ? GLIDEFS_LAN_SUBNET " " : "", GLIDEFS_TS_SUBNET4, GLIDEFS_TS_SUBNET6,
        name, path, user, group);

    if (fclose(f) != 0) return 1;
    return 0;
}

int share_port_in_use(void) {
    int s = socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0) return 0;
    int one = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in a;
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    a.sin_port = htons(GLIDEFS_SMB_PORT);
    int in_use = (bind(s, (struct sockaddr *)&a, sizeof(a)) != 0 && errno == EADDRINUSE);
    close(s);
    return in_use;
}

/* can we open a TCP connection to 127.0.0.1:port? */
static int port_accepts(int port) {
    int s = socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0) return 0;
    struct timeval tv = { 1, 0 };
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    struct sockaddr_in a;
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    a.sin_port = htons(port);
    int ok = (connect(s, (struct sockaddr *)&a, sizeof(a)) == 0);
    close(s);
    return ok;
}

int share_start_smbd(void) {
    if (share_port_in_use()) {
        log_err("TCP port %d is already in use - most likely the system's own Samba service.", GLIDEFS_SMB_PORT);
        log_err("Stop it for the duration of the share, e.g.:");
        log_err("  sudo systemctl stop smb nmb smbd        # whichever exist on your distro");
        return -1;
    }

    if (system("command -v testparm > /dev/null 2>&1") == 0 &&
        run_cmd_silent("testparm -s " GLIDEFS_SMB_CONF) != 0) {
        log_err("Generated Samba config failed validation. Run:");
        log_err("  testparm -s %s", GLIDEFS_SMB_CONF);
        return -1;
    }

    pid_t pid = fork();
    if (pid < 0) {
        log_err("fork() failed while starting smbd");
        return -1;
    }
    if (pid == 0) {
        /* Detach from the terminal and its job control: otherwise
         * closing the terminal (SIGHUP) or Ctrl-C would kill the share. */
        setsid();
        int in = open("/dev/null", O_RDONLY);
        int out = open(GLIDEFS_LOG_DIR "/smbd.out", O_WRONLY | O_CREAT | O_APPEND, 0644);
        if (in >= 0)  dup2(in, STDIN_FILENO);
        if (out >= 0) { dup2(out, STDOUT_FILENO); dup2(out, STDERR_FILENO); }
        execlp("smbd", "smbd", "-F", "--no-process-group",
               "-s", GLIDEFS_SMB_CONF, (char *)NULL);
        _exit(127);   /* exec failed */
    }

    /* wait (up to ~6s) for smbd to either die or start accepting */
    for (int i = 0; i < 30; i++) {
        int status;
        pid_t r = waitpid(pid, &status, WNOHANG);
        if (r == pid) {
            if (WIFEXITED(status) && WEXITSTATUS(status) == 127)
                log_err("Could not run smbd - is Samba installed? (see 'glidefsctl deps')");
            else
                log_err("smbd exited during startup. See %s/smbd.log and %s/smbd.out",
                        GLIDEFS_LOG_DIR, GLIDEFS_LOG_DIR);
            return -1;
        }
        if (port_accepts(GLIDEFS_SMB_PORT)) return pid;
        usleep(200000);
    }

    log_err("smbd started but isn't accepting connections on port %d. See %s/smbd.log",
            GLIDEFS_SMB_PORT, GLIDEFS_LOG_DIR);
    kill(pid, SIGTERM);
    return -1;
}

static int wait_gone(pid_t pid, int tenths) {
    for (int i = 0; i < tenths; i++) {
        int status;
        waitpid(pid, &status, WNOHANG);      /* reaps if we are the parent */
        if (!pid_is_alive(pid)) return 1;
        usleep(100000);
    }
    return 0;
}

int share_stop_smbd(int pid) {
    if (pid <= 0) return 1;
    if (!pid_comm_is(pid, "smbd")) return 0;   /* already gone / pid reused: nothing of ours to stop */

    kill(pid, SIGTERM);
    if (wait_gone(pid, 50)) return 0;
    if (pid_comm_is(pid, "smbd")) {
        kill(pid, SIGKILL);
        wait_gone(pid, 20);
    }
    return 0;
}
