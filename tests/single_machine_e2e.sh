#!/usr/bin/env bash
#
# GlideFS end-to-end test on REAL hardware, from a single machine: it hosts a
# share and then mounts it from itself over CIFS, exercising the real kernel
# mount path that tests/test_runner.sh can't (no CIFS in containers/CI).
#
#   sudo tests/single_machine_e2e.sh                     # hotspot mode (needs an AP-capable WiFi card)
#   sudo MODE=mesh tests/single_machine_e2e.sh           # mesh-only, uses your current Tailscale session
#   sudo MODE=mesh TS_AUTHKEY=tskey-auth-... tests/single_machine_e2e.sh   # ...or log in with a key
#
# Requires: root, samba, cifs-utils, curl, python3; hotspot mode also needs the
# hotspot stack (see `glidefsctl deps --host`); mesh mode needs tailscale.
# Refuses to run if a GlideFS share is already active. Exit status = failures.
set -u
cd "$(dirname "$0")/.."
BIN="$PWD/bin/glidefsctl"
MODE=${MODE:-hotspot}
FAILURES=0

pass() { printf '  \033[32mPASS\033[0m  %s\n' "$1"; }
fail() { FAILURES=$((FAILURES+1)); printf '  \033[31mFAIL\033[0m  %s\n' "$1"; [ -n "${2:-}" ] && printf '        %s\n' "$2"; }
step() { printf '\n== %s ==\n' "$1"; }
port_open() { (exec 3<>/dev/tcp/127.0.0.1/"$1") 2>/dev/null; }

[ "$(id -u)" -eq 0 ] || { echo "run as root: sudo $0"; exit 2; }
[ -x "$BIN" ] || { echo "build first: make"; exit 2; }
case "$MODE" in hotspot|mesh) ;; *) echo "MODE must be 'hotspot' or 'mesh'"; exit 2;; esac
if ! "$BIN" status 2>&1 | grep -q 'No active GlideFS share'; then
    echo "A GlideFS share is already active - refusing to touch it. Run 'sudo glidefsctl unshare' first."; exit 2
fi

OWNER=${SUDO_USER:-root}
SRV=$(mktemp -d /tmp/glidefs-e2e-srv.XXXXXX); MNT=$(mktemp -d /tmp/glidefs-e2e-mnt.XXXXXX)
chown "$OWNER" "$SRV"; echo "hello from the host" > "$SRV/host.txt"; chown "$OWNER" "$SRV/host.txt"
NAME=e2etest
STARTED=0; MOUNTED=0

cleanup() {   # always leave the machine as we found it
    [ $MOUNTED -eq 1 ] && "$BIN" disconnect $NAME -m "$MNT" -f >/dev/null 2>&1
    [ $STARTED -eq 1 ] && "$BIN" unshare >/dev/null 2>&1
    rmdir "$MNT" 2>/dev/null; rm -rf "$SRV"
}
trap cleanup EXIT

step "1. start the share ($MODE mode)"
if [ "$MODE" = mesh ]; then
    ARGS=(-M); [ -n "${TS_AUTHKEY:-}" ] && ARGS+=(-k "$TS_AUTHKEY")
    OUT=$("$BIN" share "$SRV" -n $NAME "${ARGS[@]}" 2>&1); RC=$?
else
    OUT=$("$BIN" share "$SRV" -n $NAME -s GlideE2E -p e2e-passw0rd 2>&1); RC=$?
fi
echo "$OUT" | sed 's/^/    /'
[ $RC -eq 0 ] && { STARTED=1; pass "share started"; } || { fail "share started"; exit 1; }

if [ "$MODE" = mesh ]; then
    HOST=$(grep '^TS_IP=' /run/glidefs/glidefs.state | cut -d= -f2)
else
    HOST=192.168.42.1
fi
[ -n "$HOST" ] && pass "host address is $HOST" || { fail "host address known"; exit 1; }

step "2. dashboard"
J=$(curl -s -m 5 "http://$HOST:8090/api/status")
EXPECT=$([ "$MODE" = mesh ] && echo mesh-only || echo hotspot)
echo "$J" | python3 -c "import json,sys; d=json.load(sys.stdin); sys.exit(0 if d['mode'].startswith('$EXPECT') else 1)" \
    && pass "api/status is valid JSON and reports mode $EXPECT" || fail "api/status valid + mode $EXPECT"

step "3. mount it from this machine over CIFS"
OUT=$("$BIN" connect $NAME -t "$HOST" -m "$MNT" 2>&1); RC=$?
echo "$OUT" | sed 's/^/    /'
[ $RC -eq 0 ] && { MOUNTED=1; pass "connect succeeded"; } || { fail "connect succeeded"; exit 1; }
mountpoint -q "$MNT" && pass "kernel shows a CIFS mount" || fail "kernel shows a CIFS mount"

step "4. file access through the mount"
[ "$(cat "$MNT/host.txt" 2>/dev/null)" = "hello from the host" ] && pass "host file is readable through the mount" || fail "host file is readable through the mount"
echo "written via the mount" > "$MNT/client.txt" 2>/dev/null
[ "$(cat "$SRV/client.txt" 2>/dev/null)" = "written via the mount" ] && pass "write through the mount lands in the host folder" || fail "write through the mount lands in the host folder"
[ "$(stat -c %U "$SRV/client.txt" 2>/dev/null)" = "$OWNER" ] && pass "...owned by $OWNER (not root/nobody)" || fail "...owned by $OWNER"

step "5. server-side lock tracking (what the dashboard's 'Active Locks' panel shows)"
# NOTE: proves smbd registers the open file in its lock table - not cross-client
# conflict behaviour, which needs two machines (see README, 'Testing').
exec 9<>"$MNT/host.txt"
sleep 1
smbstatus -L 2>/dev/null | grep -q 'host.txt' && pass "smbstatus -L lists the open file" || fail "smbstatus -L lists the open file"
curl -s -m 5 "http://$HOST:8090/api/status" | grep -q 'host.txt' && pass "dashboard API reports the lock" || fail "dashboard API reports the lock"
exec 9>&-
GONE=0; for _ in 1 2 3 4 5 6 7 8 9 10; do smbstatus -L 2>/dev/null | grep -q 'host.txt' || { GONE=1; break; }; sleep 0.5; done
[ $GONE -eq 1 ] && pass "lock is released when the file is closed" || fail "lock is released when the file is closed"

step "6. disconnect"
"$BIN" disconnect $NAME -m "$MNT" >/dev/null 2>&1 && MOUNTED=0
mountpoint -q "$MNT" && fail "unmounted" || pass "unmounted"

step "7. unshare"
"$BIN" unshare >/dev/null 2>&1 && STARTED=0
{ port_open 445 || port_open 8090; } && fail "ports 445/8090 closed" || pass "ports 445/8090 closed"
"$BIN" status | grep -q 'No active GlideFS share' && pass "status reports nothing active" || fail "status reports nothing active"
if [ "$MODE" = hotspot ] && command -v iw >/dev/null 2>&1; then
    iw dev 2>/dev/null | grep -q 'type AP' && fail "WiFi adapter is back out of AP mode" || pass "WiFi adapter is back out of AP mode"
fi

printf '\n==================================================\n'
[ $FAILURES -eq 0 ] && echo " ALL PASSED" || echo " $FAILURES FAILED"
printf '==================================================\n'
exit $FAILURES
