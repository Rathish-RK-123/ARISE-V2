# ARISE VERSION 2 — Raspberry Pi Physical Validation Plan

## 1. Overview
This plan specifies the exact physical verification steps to be executed on a real Raspberry Pi (e.g. Pi 4 / Pi 5 running 64-bit Raspberry Pi OS) following packaging implementation in Phase 4.4.

## 2. Validation Test Cases

### TC-01: Package Installation
- Command: `sudo dpkg -i arise_2.0.0_arm64.deb`
- Verification: Files installed to `/usr/sbin/arised`, `/usr/sbin/arise-status`, `/usr/lib/arise/plugins/`, `/etc/arise/arise.yaml`. User `arise` created cleanly.

### TC-02: Daemon Systemd Lifecycle
- Commands:
  - `sudo systemctl start arised`
  - `sudo systemctl status arised`
  - `sudo systemctl restart arised`
  - `sudo systemctl stop arised`
- Verification: Zero errors in `journalctl -u arised`. Process terminates cleanly without orphaned threads or memory leaks.

### TC-03: ARM64 Hardware Discovery
- Command: `arise-status`
- Verification: Displays `cpu_arch : aarch64`, ARM core count, `NEON` SIMD flags, `/sys/class/thermal/thermal_zone0/temp`, and cgroup v2 status.

### TC-04: Real Workload Execution under CGroup Limits
- Verification: Submit PatchTST / Whisper workload to `arised`. Verify `/sys/fs/cgroup/arise.slice/cpu.stat` records process CPU throttling when thermal limits are approached.

### TC-05: Observability & Status JSON Export
- Verification: Inspect `/run/arise/status.json` on Raspberry Pi. Confirm health state updates dynamically from `HEALTHY` to `DEGRADED` / `HARDWARE_LIMITED` during thermal stress.
