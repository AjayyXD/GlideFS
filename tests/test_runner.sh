#!/usr/bin/env bash
#
# GlideFS test runner.   Usage:  tests/test_runner.sh   (or: make test)
#
#   1. build          clean compile, zero warnings
#   2. unit tests     tests/unit_tests.c (no root needed, isolated run dir + port)
#   3. CLI behaviour  argument validation etc. - runs UNPRIVILEGED on purpose
#   4. integration    real smbd + dashboard, with a scripted fake `tailscale`
#                     (tests/mock/tailscale). Needs root, samba, free ports
#                     445/8090 - otherwise these are reported as SKIP.
#
# Nothing here needs WiFi hardware or a real tailnet. Exit status = number of
# failures. The hotspot path and real two-machine behaviour are covered by
# tests/single_machine_e2e.sh (needs hardware).
set -u
cd "$(dirname "$0")/.."
ROOT=$(pwd)
BIN="$ROOT/bin/glidefsctl"

PASS=0; FAIL=0; SKIP=0
pass() { PASS=$((PASS+1)); printf '  \033[32mPASS\033[0m  %s\n' "$1"; }
fail() { FAIL=$((FAIL+1)); printf '  \033[31mFAIL\033[0m  %s\n' "$1"; [ -n "${2:-}" ] && printf '        %s\n' "$2"; }
skip() { SKIP=$((SKIP+1)); printf '  \033[33mSKIP\033[0m  %s  (%s)\n' "$1" "$2"; }
section() { printf '\n== %s ==\n' "$1"; }

# run glidefsctl as an unprivileged user when we are root, so argument
# validation is proven to work *before* any root check
if [ "$(id -u)" -eq 0 ] && command -v setpriv >/dev/null 2>&1; then
    unpriv() { setpriv --reuid=65534 --regid=65534 --clear-groups "$@"; }
else
    unpriv() { "$@"; }
fi

# port_open <port>: can we connect to 127.0.0.1:<port>? (no ss/netstat needed)
port_open() { (exec 3<>/dev/tcp/127.0.0.1/"$1") 2>/dev/null; }

# expect <name> <extended-regex> <command...>: output must match
expect() {
    local name=$1 pat=$2; shift 2
    local out; out=$("$@" 2>&1); local rc=$?
    if echo "$out" | grep -Eq -- "$pat"; then pass "$name"; else fail "$name" "wanted /$pat/, got rc=$rc: $(echo "$out" | head -2 | tr '\n' '|')"; fi
}
# expect_fail: additionally requires a non-zero exit status
expect_fail() {
    local name=$1 pat=$2; shift 2
    local out; out=$("$@" 2>&1); local rc=$?
    if [ $rc -ne 0 ] && echo "$out" | grep -Eq -- "$pat"; then pass "$name"; else fail "$name" "wanted rc!=0 and /$pat/, got rc=$rc: $(echo "$out" | head -2 | tr '\n' '|')"; fi
}

# ------------------------------------------------------------------ build
section "1. build"
make clean >/dev/null 2>&1
BUILD_LOG=$(make 2>&1); BUILD_RC=$?
[ $BUILD_RC -eq 0 ] && pass "make succeeds" || fail "make succeeds" "$(echo "$BUILD_LOG" | tail -3)"
if echo "$BUILD_LOG" | grep -qiE "warning:|error:"; then fail "zero warnings under -Wall -Wextra" "$(echo "$BUILD_LOG" | grep -iE 'warning:|error:' | head -2)"; else pass "zero warnings under -Wall -Wextra"; fi
[ -x "$BIN" ] && pass "bin/glidefsctl produced" || fail "bin/glidefsctl produced"
if [ -f third_party/hotspotctl/makefile ] || [ -f third_party/hotspotctl/Makefile ]; then
    [ -x bin/hotspotctl ] && pass "vendored hotspotctl built and copied to bin/" || fail "vendored hotspotctl built and copied to bin/"
else skip "vendored hotspotctl build" "submodule not checked out (fine for clients / mesh-only hosts)"; fi

# header must be generated from the asset (no stale embedded dashboard)
if python3 - <<'PY' 2>/dev/null
import re,sys
h=open('include/dashboard_html.h').read()
b=bytes(int(x) for x in re.findall(r'\d+',re.search(r'DASHBOARD_HTML\[\] = \{(.*?)\};',h,re.S).group(1)))[:-1]
sys.exit(0 if b==open('assets/dashboard.html','rb').read() else 1)
PY
then pass "embedded dashboard == assets/dashboard.html"; else fail "embedded dashboard == assets/dashboard.html"; fi

# -------------------------------------------------------------- unit tests
section "2. unit tests (tests/unit_tests.c)"
UDIR=$(mktemp -d)
if gcc -Wall -Wextra -O1 -Iinclude -DGLIDEFS_RUN_DIR=\"$UDIR\" -DGLIDEFS_DASH_PORT=18090 \
       -o "$UDIR/unit_tests" tests/unit_tests.c src/util.c src/state.c src/share.c src/dashboard.c 2>"$UDIR/cc.log"; then
    pass "unit test binary compiles"
    "$UDIR/unit_tests" 2>/dev/null | sed 's/^/    /'
    URC=${PIPESTATUS[0]}
    [ "$URC" -eq 0 ] && pass "all unit tests pass" || fail "all unit tests pass" "see FAIL lines above"
else
    fail "unit test binary compiles" "$(head -3 "$UDIR/cc.log")"
fi
rm -rf "$UDIR"

# --------------------------------------------------------------- CLI tests
section "3. CLI behaviour (run unprivileged: validation must precede the root check)"
expect "--version"                         '^glidefsctl v[0-9]'                    "$BIN" --version
expect "--help lists mesh-only + connect -t" 'mesh-only'                           "$BIN" --help
expect "no args prints usage"              'Usage:'                                 "$BIN"
expect_fail "unknown command rejected"     'Unknown command'                       "$BIN" frobnicate
expect "status with nothing shared"        'No active GlideFS share'               "$BIN" status
expect "deps lists tailscale as optional"  'tailscale .*\(optional\)|\[ok\] tailscale' "$BIN" deps
expect_fail "deps rejects unknown flag"    'Unknown option'                        "$BIN" deps --bogus
expect "deps --mesh-host checks smbd+tailscale" 'smbd'                             "$BIN" deps --mesh-host

expect_fail "connect: no args"             'Usage:'                                 unpriv "$BIN" connect
expect_fail "connect: missing -p"          'Missing required -p'                    unpriv "$BIN" connect design
expect_fail "connect: -k without -t"       '-k only makes sense together with -t'   unpriv "$BIN" connect design -p secret123 -k tskey-abc
expect_fail "connect: hostile -t rejected" "expects an IPv4"                        unpriv "$BIN" connect design -t 'a;touch /tmp/x'
expect_fail "connect: bad share name"      'Invalid share name'                     unpriv "$BIN" connect 'a]b' -p secret123
expect_fail "connect: short wifi password" '8-63'                                   unpriv "$BIN" connect design -p short
expect_fail "disconnect: no args"          'Usage:'                                 unpriv "$BIN" disconnect
expect_fail "disconnect: bad name"         'Invalid share name'                     unpriv "$BIN" disconnect '../etc'

mkdir -p /tmp/glidefs-test-dir
expect_fail "share: no args"               'Usage:'                                 unpriv "$BIN" share
expect_fail "share: missing -n"            'Missing required -n'                    unpriv "$BIN" share /tmp/glidefs-test-dir
expect_fail "share: path must exist"       'does not exist'                         unpriv "$BIN" share /nonexistent/dir -n x
expect_fail "share: path must be a dir"    'not a directory'                        unpriv "$BIN" share /etc/hostname -n x
expect_fail "share: ']' in name (conf injection)" 'Invalid share name'              unpriv "$BIN" share /tmp/glidefs-test-dir -n 'a]b'
expect_fail "share: reserved name 'global'" 'Invalid share name'                    unpriv "$BIN" share /tmp/glidefs-test-dir -n global
expect_fail "share: short password"        '8-63'                                   unpriv "$BIN" share /tmp/glidefs-test-dir -n x -p short
expect_fail "share: SSID > 32 chars"       'SSID must be'                           unpriv "$BIN" share /tmp/glidefs-test-dir -n x -s 123456789012345678901234567890123 -p goodpassword
expect_fail "share: unknown option"        'Unknown option|unrecognized|invalid option' unpriv "$BIN" share /tmp/glidefs-test-dir -n x --nope
expect_fail "unshare needs root"           'root|No active'                         unpriv "$BIN" unshare

# --------------------------------------------------- integration (real smbd)
section "4. integration: mesh-only share with real smbd + fake tailscale"
SKIPREASON=""
[ "$(id -u)" -eq 0 ]                          || SKIPREASON="needs root"
command -v smbd >/dev/null 2>&1               || SKIPREASON="smbd (samba) not installed"
command -v curl >/dev/null 2>&1               || SKIPREASON="curl not installed"
if [ -z "$SKIPREASON" ] && { port_open 445 || port_open 8090; }; then SKIPREASON="port 445 or 8090 already in use"; fi
if [ -z "$SKIPREASON" ] && ! "$BIN" status 2>&1 | grep -q 'No active GlideFS share'; then SKIPREASON="a real GlideFS share is active - refusing to touch it"; fi

if [ -n "$SKIPREASON" ]; then
    skip "mesh-only lifecycle (share, SMB access, dashboard, ACL, unshare)" "$SKIPREASON"
else
    export MOCK_TS_STATE=$(mktemp -d)
    export PATH="$ROOT/tests/mock:$PATH"
    MADE_SOCK=0
    if [ ! -e /var/run/tailscale/tailscaled.sock ]; then mkdir -p /var/run/tailscale && touch /var/run/tailscale/tailscaled.sock && MADE_SOCK=1; fi
    SRV=$(mktemp -d); echo hello > "$SRV/hello.txt"; chmod 755 "$SRV"

    expect_fail "mesh-only without key while tailscale is down" 'no auth key'        "$BIN" share "$SRV" -n demo --mesh-only
    expect_fail "mesh-only with a bad key"                      "tailscale up' failed" "$BIN" share "$SRV" -n demo --mesh-only -k tskey-bad
    [ ! -f /run/glidefs/glidefs.state ] && pass "failed starts leave no state behind" || fail "failed starts leave no state behind"

    OUT=$("$BIN" share "$SRV" -n demo -M -k tskey-good 2>&1); RC=$?
    [ $RC -eq 0 ] && echo "$OUT" | grep -q 'GlideFS is live (mesh-only)' && pass "mesh-only share starts" || { fail "mesh-only share starts" "$(echo "$OUT" | tail -3 | tr '\n' '|')"; }
    echo "$OUT" | grep -q 'connect demo -t 100.64.9.9' && pass "prints a ready-to-paste connect command" || fail "prints a ready-to-paste connect command"
    echo "$OUT" | grep -qi 'SSID\|Password' && fail "mesh-only prints no hotspot credentials" || pass "mesh-only prints no hotspot credentials"
    grep -q 'MESH_ONLY=1' /run/glidefs/glidefs.state && grep -q 'IFACE=$' /run/glidefs/glidefs.state && grep -q 'TS_OWNED=1' /run/glidefs/glidefs.state && pass "state records mesh-only + ownership" || fail "state records mesh-only + ownership"
    ! grep -qi 'password' /run/glidefs/glidefs.state && pass "state file holds no password" || fail "state file holds no password"
    expect "status reports mesh-only + running" 'mesh-only' "$BIN" status
    port_open 445  && pass "smbd is accepting connections on 445"  || fail "smbd is accepting connections on 445"
    port_open 8090 && pass "dashboard is accepting connections on 8090" || fail "dashboard is accepting connections on 8090"

    if command -v smbclient >/dev/null 2>&1; then
        OUT=$(smbclient -N -m SMB3 //127.0.0.1/demo -c 'ls; put '"$SRV"'/hello.txt copy.txt; ls' 2>&1)
        echo "$OUT" | grep -q 'hello.txt' && pass "guest can list the share over SMB" || fail "guest can list the share over SMB" "$(echo "$OUT" | head -2 | tr '\n' '|')"
        [ -f "$SRV/copy.txt" ] && pass "guest write lands in the host folder" || fail "guest write lands in the host folder"
        OTHER=$(hostname -I 2>/dev/null | awk '{print $1}')
        if [ -n "$OTHER" ] && [ "$OTHER" != "127.0.0.1" ]; then
            smbclient -N -m SMB3 //$OTHER/demo -c ls >/dev/null 2>&1 && fail "ACL: non-allowed source address is refused ($OTHER)" || pass "ACL: non-allowed source address is refused ($OTHER)"
        else skip "ACL check from a non-allowed address" "no second local address"; fi
    else skip "SMB guest access + ACL checks" "smbclient not installed"; fi

    J=$(curl -s -m 5 http://127.0.0.1:8090/api/status)
    echo "$J" | python3 -c "
import json,sys
d=json.load(sys.stdin)
assert d['mode']=='mesh-only' and d['mesh_only'] is True and d['ssid']=='' and d['host_ip']==d['tailscale_ip']
ips=[x['ip'] for x in d['devices']]
assert '100.64.9.9' not in ips, 'self listed as a peer'
assert ips==['100.64.1.5','100.64.1.6'], ips
assert [x['state'] for x in d['devices']]==['ONLINE','OFFLINE']
" 2>/tmp/glidefs-json.err && pass "dashboard: mesh-only mode, peers listed (self excluded, online/offline)" || fail "dashboard: mesh-only mode, peers listed" "$(tail -1 /tmp/glidefs-json.err)"
    CODE=$(curl -s -m 5 -o /dev/null -w '%{http_code}' http://127.0.0.1:8090/); [ "$CODE" = "200" ] && pass "dashboard page served" || fail "dashboard page served" "http=$CODE"
    OTHER=$(hostname -I 2>/dev/null | awk '{print $1}')
    if [ -n "$OTHER" ] && [ "$OTHER" != "127.0.0.1" ]; then
        CODE=$(curl -s -m 5 -o /dev/null -w '%{http_code}' http://$OTHER:8090/api/status)
        [ "$CODE" = "403" ] && pass "dashboard refuses a non-allowed source address (403)" || fail "dashboard refuses a non-allowed source address" "http=$CODE"
    fi
    expect_fail "a second share while one is live is refused" 'already active' "$BIN" share "$SRV" -n other -M

    "$BIN" unshare >/dev/null 2>&1
    sleep 0.3
    # (a zombie entry - killed but not yet reaped by init - is not "running")
    ps -eo stat,comm | awk '$2=="smbd" && $1 !~ /^Z/ {found=1} END{exit !found}' && fail "unshare stops smbd" || pass "unshare stops smbd"
    { port_open 445 || port_open 8090; } && fail "unshare closes ports 445/8090" || pass "unshare closes ports 445/8090"
    [ ! -f /run/glidefs/glidefs.state ] && [ ! -f /run/glidefs/smb.conf ] && pass "unshare removes state + generated config" || fail "unshare removes state + generated config"
    [ ! -f "$MOCK_TS_STATE/up" ] && pass "unshare logs out of a tailnet GlideFS joined" || fail "unshare logs out of a tailnet GlideFS joined"

    # already on a tailnet: use it, don't need a key, and never log the user out
    touch "$MOCK_TS_STATE/up"; : > "$MOCK_TS_STATE/calls.log"
    OUT=$("$BIN" share "$SRV" -n demo --mesh-only 2>&1)
    echo "$OUT" | grep -q 'already connected' && pass "existing Tailscale session is reused (no key needed)" || fail "existing Tailscale session is reused" "$(echo "$OUT" | tail -2 | tr '\n' '|')"
    grep -q 'TS_OWNED=0' /run/glidefs/glidefs.state && pass "...and is recorded as not ours" || fail "...and is recorded as not ours"
    "$BIN" unshare >/dev/null 2>&1
    grep -q 'tailscale down' "$MOCK_TS_STATE/calls.log" && fail "unshare leaves the user's own Tailscale session alone" || pass "unshare leaves the user's own Tailscale session alone"
    rm -f "$MOCK_TS_STATE/up"

    # a share whose processes died (crash/reboot) must be recoverable
    "$BIN" share "$SRV" -n demo -M -k tskey-good >/dev/null 2>&1
    kill -9 $(grep SMBD_PID /run/glidefs/glidefs.state | cut -d= -f2) $(grep DASHBOARD_PID /run/glidefs/glidefs.state | cut -d= -f2) 2>/dev/null; sleep 0.5
    expect "status notices the dead share" 'NOT running' "$BIN" status
    OUT=$("$BIN" share "$SRV" -n demo -M -k tskey-good 2>&1)
    echo "$OUT" | grep -q 'leftover state' && echo "$OUT" | grep -q 'GlideFS is live' && pass "stale state is cleaned up and the new share starts" || fail "stale state is cleaned up and the new share starts" "$(echo "$OUT" | head -3 | tr '\n' '|')"
    "$BIN" unshare >/dev/null 2>&1

    # something else already on 445 (e.g. the distro's samba service)
    python3 -c "
import socket,time
s=socket.socket(); s.setsockopt(socket.SOL_SOCKET,socket.SO_REUSEADDR,1); s.bind(('0.0.0.0',445)); s.listen(1); time.sleep(6)" &
    BLK=$!; sleep 0.7
    OUT=$("$BIN" share "$SRV" -n demo -M -k tskey-good 2>&1); RC=$?
    [ $RC -ne 0 ] && echo "$OUT" | grep -q 'port 445 is already in use' && pass "port 445 taken: clear error" || fail "port 445 taken: clear error" "$(echo "$OUT" | tail -2 | tr '\n' '|')"
    [ ! -f "$MOCK_TS_STATE/up" ] && [ ! -f /run/glidefs/glidefs.state ] && pass "...and everything it had started is rolled back" || fail "...and everything it had started is rolled back"
    kill $BLK 2>/dev/null; wait $BLK 2>/dev/null

    rm -rf "$SRV" "$MOCK_TS_STATE"
    [ $MADE_SOCK -eq 1 ] && rm -f /var/run/tailscale/tailscaled.sock
fi
rm -rf /tmp/glidefs-test-dir /tmp/glidefs-json.err

printf '\n==================================================\n'
printf ' %d passed, %d failed, %d skipped\n' $PASS $FAIL $SKIP
printf '==================================================\n'
exit $FAIL
