<div align="center">

<img src="assets/banner.svg" alt="GlideFS" width="100%" />

<h3>A shared folder that just works — over its own WiFi hotspot, over Tailscale, or both.</h3>

<p>
<a href="#quick-start">Quick start</a> ·
<a href="#modes">Modes</a> ·
<a href="#usage">Usage</a> ·
<a href="#security-model">Security</a> ·
<a href="#testing">Testing</a> ·
<a href="#troubleshooting">Troubleshooting</a>
</p>

</div>

GlideFS turns a folder into something a small group can use like a normal local directory — no cloud account, no router configuration, no manual network setup. One machine **hosts**: it serves the folder over Samba and (optionally) broadcasts a WiFi hotspot and/or joins a Tailscale network. Everyone else **connects** and the folder is mounted on their machine. A live dashboard shows who is connected and which files are locked.

It is a small C program (`glidefsctl`) that orchestrates proven tools — Samba, hostapd/dnsmasq (via the bundled `hotspotctl`), and Tailscale — instead of inventing a sync protocol.

## Quick start

```bash
git clone --recurse-submodules <repo-url> && cd glidefs
make && sudo make install
glidefsctl deps                      # what's missing on this machine?
sudo glidefsctl deps --install       # install it (apt / pacman / dnf / zypper / apk)
```

**Same room — hotspot:**
```bash
# on the host
sudo glidefsctl share ~/Projects -n team -s TeamNet -p sharedsecret

# on a friend's laptop
sudo glidefsctl connect team -s TeamNet -p sharedsecret
```

**Anywhere — Tailscale only (no hotspot, no WiFi adapter needed):**
```bash
# on the host (already on Tailscale? no key needed)
sudo glidefsctl share ~/Projects -n team --mesh-only

# on a friend's machine (same tailnet) - use the IP `share` printed
sudo glidefsctl connect team -t 100.64.1.7
```
`share` prints the exact `connect` command to give your friend. The folder appears at `~/GlideFS/team`.

## Modes

| | Hotspot | Hotspot + mesh | Mesh-only |
|---|---|---|---|
| Command | `share … -s -p` | `share … -s -p -k KEY` | `share … --mesh-only [-k KEY]` |
| Needs an AP-capable WiFi card | yes | yes | **no** |
| Needs Tailscale | no | yes | yes |
| Reachable by | devices on the hotspot | hotspot devices **and** tailnet | tailnet devices |
| Works with no internet | yes | hotspot part yes | no |
| Dashboard at | `192.168.42.1:8090` | both | `<tailscale-ip>:8090` |

Samba listens on every interface at once, so adding the mesh to a running hotspot share never restarts anything or disturbs connected clients. Which path a *client* uses is chosen at connect time:

```bash
sudo glidefsctl connect team -s TeamNet -p sharedsecret -t 100.64.1.7
# tries the hotspot first; falls back to the Tailscale address if the hotspot is unreachable
```

## Features

- **One-command hosting and joining**, with a ready-to-paste connect command printed for you
- **Native file locking** via Samba oplocks — a second writer gets the OS's real "file is locked" error, never a `file (conflicted copy)` 
- **Live dashboard**: devices (hotspot neighbours or Tailscale peers), throughput, Samba sessions and locks, mode
- **Safe by default**: the share only answers hotspot/tailnet/local addresses (see [Security](#security-model)); no secrets are written to disk; every user-supplied value is validated and shell-quoted
- **Clean teardown**: `unshare` stops exactly what GlideFS started — and never logs you out of a Tailscale session that was already yours
- **Self-healing**: leftover state from a crash/reboot is detected and cleaned up by the next `share`; failed starts roll back fully
- **Dependency doctor**: `glidefsctl deps` tells you what's missing and the exact command to fix it

## Requirements

| | Host (hotspot) | Host (mesh-only) | Client |
|---|---|---|---|
| Linux | ✓ | ✓ | ✓ |
| `samba` (`smbd`) | ✓ | ✓ | |
| `hostapd dnsmasq nftables iproute2 iw rfkill` + AP-capable WiFi | ✓ | | |
| `tailscale` | optional | ✓ | only for `-t` over a tailnet |
| `cifs-utils` (`mount.cifs`) | | | ✓ |
| NetworkManager (`nmcli`) | | | only to auto-join the hotspot |
| root (`sudo`) | ✓ | ✓ | ✓ (mounting is privileged) |

```bash
# Debian / Ubuntu
sudo apt install hostapd dnsmasq nftables iproute2 iw rfkill samba      # host (hotspot)
sudo apt install cifs-utils network-manager                              # client
curl -fsSL https://tailscale.com/install.sh | sh                         # tailscale (not in default apt repos)

# Arch
sudo pacman -S hostapd dnsmasq nftables iproute2 iw rfkill samba         # host (hotspot)
sudo pacman -S cifs-utils networkmanager tailscale                       # client / tailscale
```
> **Debian/Ubuntu heads-up:** installing `samba` also starts the system's own `smbd` on port 445, which GlideFS needs free. Before hosting run `sudo systemctl disable --now smbd nmbd` (on Arch the units are `smb`/`nmb` and aren't started by default). GlideFS detects the clash and tells you, but it's easier to avoid.

Check whether your WiFi card can host a hotspot: `iw list | grep -A8 "Supported interface modes"` must list `AP`. If it can't, use `--mesh-only`.

## Build

```bash
make              # bin/glidefsctl  (+ bin/hotspotctl when the submodule is present)
sudo make install
make test         # see Testing
```
`hotspotctl` (the git submodule in `third_party/`) is only needed on machines that **host a hotspot**. Clients and mesh-only hosts build fine without it (`make` prints a note). Cloned without `--recurse-submodules`? `git submodule update --init --recursive`.
The dashboard page is embedded in the binary; `make` regenerates `include/dashboard_html.h` whenever `assets/dashboard.html` changes.

## Usage

### Host
```bash
sudo glidefsctl share <path> -n <name> [-s <ssid>] [-p <password>] [-k <authkey>] [-M|--mesh-only] [-d]
sudo glidefsctl unshare
glidefsctl status
```
| Flag | Meaning |
|---|---|
| `-n <name>` | **required.** Share name: 1–64 of `A-Z a-z 0-9 . _ -` (not `global`/`homes`/`printers`) |
| `-s <ssid>` | hotspot name (default `GlideFS-<name>`; 1–32 printable ASCII) |
| `-p <password>` | WPA2 passphrase, 8–63 chars. **Auto-generated (12 chars, from `/dev/urandom`) and printed if omitted** |
| `-k <authkey>` | also reachable over Tailscale. Logs in with this key *only if* the machine isn't already on a tailnet. Create one at <https://login.tailscale.com/admin/settings/keys> |
| `-M`, `--mesh-only` | no hotspot at all; `-s/-p` are ignored. Uses your existing Tailscale session, or `-k` |
| `-d` | debug: keep hostapd/dnsmasq output |

`unshare` stops the dashboard, Samba, the hotspot (if one was started) and — only if GlideFS itself brought Tailscale up — takes it down again. Pids are verified before anything is signalled.

### Client
```bash
sudo glidefsctl connect <name> -p <wifi-password> [-s <ssid>]            # via the hotspot
sudo glidefsctl connect <name> -t <host> [-k <authkey>]                  # via Tailscale / any reachable IPv4 or DNS name
sudo glidefsctl connect <name> -p <pw> -s <ssid> -t <host>               # hotspot first, then <host>
        [-m <mountpoint>]            # default ~/GlideFS/<name>, owned by you
sudo glidefsctl disconnect <name> [-m <mountpoint>] [-f]                  # -f: lazy unmount if the host vanished
```
- Already on the hotspot WiFi (joined by hand)? `connect` notices and skips the join — `nmcli` isn't required in that case.
- `-t` alone never touches WiFi. `-k` (with `-t`) logs this machine in to Tailscale first.
- Argument errors are reported **before** the root check, so you see what's wrong without `sudo` first.

### Dependencies
```bash
glidefsctl deps [--host | --client | --mesh-host] [--with-mesh]
sudo glidefsctl deps --install
```
Tailscale is *optional* (listed, not counted as missing) unless you pass `--with-mesh`/`--mesh-host`, so plain hotspot users aren't nagged for it. On apt/dnf/zypper systems Tailscale isn't in the default repos; `deps` prints the official one-liner instead of pretending a package exists.

### Dashboard
Open `http://192.168.42.1:8090` (hotspot) or `http://<tailscale-ip>:8090` (mesh) from any permitted device. It refreshes every 2 s and shows the mode, SSID, live up/down throughput, connected devices (hotspot neighbours, or Tailscale peers in mesh-only mode), and active Samba sessions and file locks.

## How it works

```mermaid
flowchart LR
    subgraph Host
        S["smbd :445<br/>hosts allow: hotspot + tailnet + loopback"]
        D["dashboard :8090<br/>same allow-list"]
    end
    C1["Client on the hotspot<br/>192.168.42.0/24"] -->|guest SMB mount| S
    C2["Client on the tailnet<br/>100.64.0.0/10"] -->|guest SMB mount| S
    C1 -.-> D
    C2 -.-> D
```
`share` writes `/run/glidefs/smb.conf`, validates it with `testparm`, starts `smbd` detached from your terminal (so closing it doesn't kill the share), waits until it really accepts connections, then starts the dashboard (its port is bound *before* forking, so a clash is reported instead of silently "succeeding"). Files are written as the `sudo`-invoking user, not root. State lives in `/run/glidefs/glidefs.state` (mode 0644, **no secrets**).

## Security model

GlideFS is for a small group of people who trust each other — the share is **guest-writable by design**. What keeps it from being open to the world:

- **Network allow-list.** Samba (`hosts allow` / `hosts deny = ALL`) and the dashboard answer only loopback, the hotspot subnet (hotspot modes) and the Tailscale ranges. The host's uplink network (office/campus LAN) cannot reach either — even though both listen on all interfaces so the mesh can be added without a restart.
- **Hotspot password** is the access control for the hotspot path; the **tailnet ACL** is the access control for the mesh path. Anyone you let onto either can read and write the folder.
- **No secrets at rest**: GlideFS never writes the WiFi password or Tailscale key to disk. (A key passed with `-k` is visible in `ps` while `tailscale up` runs.)
- **Input handling**: share names, SSIDs, passwords and hosts are validated; everything interpolated into a shell command is single-quote-escaped; share names/paths can't inject into `smb.conf`.
- **Generated passwords** come from the kernel CSPRNG.
- Don't share a folder that contains symlinks you don't want followed — `wide links` is off, but treat the folder as world-writable to the group.

## Testing

```bash
make test            # or: bash tests/test_runner.sh
```
Runs without WiFi hardware or a tailnet:

1. **Build** — clean compile, zero warnings, embedded dashboard matches the asset.
2. **Unit tests** (`tests/unit_tests.c`, ~70 checks) — quoting, validators, CSPRNG uniformity, state round-trip (no password written), `smb.conf` generation (+ `testparm`), dashboard JSON (incl. hostile/invalid-UTF-8 input), the HTTP server (404/405, idle-connection stall), zombie-aware pid checks. Uses a temp run dir and port, so it's safe next to a live share.
3. **CLI behaviour** — every argument-validation path, run *unprivileged*.
4. **Integration** — a real `smbd` and dashboard with a scripted fake `tailscale` (`tests/mock/tailscale`): mesh-only lifecycle, SMB guest read/write, the access-list refusing a non-allowed address, peers on the dashboard, already-on-Tailscale reuse, crash recovery, port-445 conflict with full rollback. Skipped (not failed) without root/samba, and refuses to touch a real active share.

**Not covered by `make test`** (needs hardware): the hotspot itself and a real kernel CIFS mount. Run `sudo tests/single_machine_e2e.sh` (or `MODE=mesh …`) on a real machine for that — it hosts, mounts from itself, checks file I/O and server-side lock tracking, disconnects and tears down. Cross-client lock *conflicts* need two machines: open the same file from both and expect the second to get "file in use".

## Known limitations

- **What has and hasn't been verified.** `make test` covers everything that doesn't need hardware (see [Testing](#testing)). The hotspot itself, a real kernel CIFS mount, and the hotspot-then-mesh fallback in `connect` have only been exercised against scripted stand-ins, not on two real machines. Run `sudo tests/single_machine_e2e.sh` on yours before relying on them.
- **No live failover.** Path selection (hotspot vs mesh) happens when `connect` runs. If a client walks out of WiFi range mid-session, re-run `connect … -t <host>`; the mount doesn't silently move paths.
- One share per host at a time.
- Tailscale auth keys passed with `-k` appear in the process list briefly.
- IPv4 only for clients (`-t`); the Samba allow-list already includes the tailnet IPv6 range.
- Linux only.

## Troubleshooting

| Symptom | Fix |
|---|---|
| `hotspotctl not found` | `git submodule update --init --recursive && make` (only needed for hotspot hosting) |
| `Missing host dependencies` | `glidefsctl deps --host`, then `sudo glidefsctl deps --install` |
| Hotspot won't start | `iw list` must show `AP`; details in `/run/hotspotctl/`. No AP support → use `--mesh-only` |
| `TCP port 445 is already in use` | the distro's own Samba service: `sudo systemctl stop smb nmb smbd` for the duration |
| `smbd exited during startup` | `/run/glidefs/logs/smbd.log` and `smbd.out` |
| `Missing required -p` on `connect -t …` | upgrade — `-p` is only for the hotspot path now |
| Client can't join the hotspot | needs NetworkManager; otherwise join WiFi by hand and re-run `connect` |
| Mesh connect fails | `tailscale status` on both machines — same tailnet? host still sharing? |
| `share -k` says Tailscale failed (hotspot mode) | hotspot keeps running; run `sudo tailscale up` yourself and re-`share` |
| Stuck mount after the host vanished | `sudo glidefsctl disconnect <name> -f` |
| `status` says "NOT running" | the share died (crash/reboot); `sudo glidefsctl unshare` (or just `share` again) cleans up |

## Project layout
```
Makefile                 build, `make test`, generates include/dashboard_html.h
src/main.c cli.c         command dispatch + command implementations
src/share.c              smb.conf generation, smbd start/stop
src/dashboard.c          embedded HTTP server + /api/status
src/network.c            Tailscale up/down/IP (reuses an existing session)
src/client.c             hotspot join, CIFS mount/umount, ~/.glidefs/mounts
src/hotspot.c            wraps hotspotctl
src/deps.c               dependency detection / install
src/state.c util.c       run-state file; quoting, validation, CSPRNG, pid helpers
assets/dashboard.html    dashboard page (embedded at build time)
tests/                   unit_tests.c, test_runner.sh, single_machine_e2e.sh, mock/tailscale
third_party/hotspotctl   git submodule
```

