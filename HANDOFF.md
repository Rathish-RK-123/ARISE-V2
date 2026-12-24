# ARISE-V2 handoff (24 Dec 2026)

Start here, then read [ARISE_STATUS_REPORT.md](ARISE_STATUS_REPORT.md), the authoritative record. If they disagree, the report wins.

## What ARISE is

A C++20 daemon, `arised`, that runs an AI inference workload on an edge board (Raspberry Pi 4 first), lowers its intensity when the board is at risk, and recovers from faults.

**Read this first:** `README.md` describes the **target product**, not the current code. Do not treat its feature list as implemented. Implementation status is in the report, sections 4, 5 and 11.

## Repository

- Branch `main`, remote `origin` (`github.com:Rathish-RK-123/ARISE-V2`).
- Two local branches, `backup/before-trailer-removal-b6003c7` and `backup/gh007-main-88b8d2e`, are safety copies from earlier history rewrites. They are not meant to be pushed.
- Commit hashes quoted in older report entries predate a history rewrite on 22 Dec.

## Done so far

| When | Work |
|---|---|
| up to 20 Aug | Phases 1 to 4: core daemon, plugins, backends, packaging (report, Appendix A) |
| 17 to 18 Dec | Stability fixes, fault diagnosis and recovery (Phase 5), forecasting (Phase 6), first Pi runs |
| 21 to 22 Dec | Plugin process isolation, integrity list, CPU quota fix, self-load fix in forecasting; validated on the Pi with TinyLlama |
| 23 Dec | Privileged Pi validation: kernel CPU quota, worker-only cgroup, enforced lifecycle, installed systemd service; `/usr` install fix |
| 23 Dec | README rewritten around the target product, with an architecture mind map |

Last full test run on the Pi (23 Dec): 289 passed, 2 failed, 12 skipped. The failures need a Whisper model and built release packages. No tests have been run since; the later commits change documentation only.

## Not done or not validated

- Pi: kernel memory limits under pressure, multi-hour cooled soak, power draw, ARM sanitizer builds, Whisper and CV workloads.
- Worker memory growth in the enforced lifecycle check failed 2 of 4 runs (threshold 4 MB). Cause unexplained.
- Thermal margin is thin: TinyLlama peaks near 84 C against the 85 C trip.
- Thermal predictor is not calibrated; thermal states flap.
- Forecasting shows no benefit; keep `adapt: false`.
- Plugin signatures are not implemented (SHA-256 list only).
- One daemon runs one workload.

## Open bugs confirmed in the source on 23 Dec (not fixed)

- A native ARM `.deb` is labelled `amd64`: `arm64` is set only when cross-compiling (`CMakeLists.txt`, CPack section).
- The logger truncates its log at start, and in a source tree overwrites the tracked `arise.log` (`src/logger.cpp`).
- Plugin search falls back to `./build` and `.` (`src/main.cpp`, `src/wal/plugin_manager.cpp`).

## Suggested next steps

1. Fix the three bugs above; they need only the laptop.
2. Add cooling to the Pi, then run a long soak and test memory limits under pressure.
3. Calibrate the thermal predictor and widen or tune the hysteresis.
4. Investigate the worker memory-growth variance.
5. Implement real plugin signatures.

## Build and test

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DARISE_FETCH_GTEST=ON
cmake --build build --parallel
python3 scripts/make_test_fixtures.py
ctest --test-dir build --output-on-failure
```

Some tests also need a delegated cgroup scope, local models or built packages (report, section 6 and the update log).

## Raspberry Pi

- Access, deployment without GitHub and the checklist: report, section 10.
- On 23 Dec `arised.service` was left installed, stopped and disabled, and `cgroup_enable=memory` was added to `/boot/firmware/cmdline.txt`. Undo steps: `scripts/pi/SUDO_VALIDATION_COMMANDS.md`.
- The Pi was updated by git bundle, so check its `HEAD` before deploying.

## Owner's rules

- The owner pushes. No amend, rebase, force-push or author rewrite without approval.
- Ask before `sudo`, package installs, boot or service changes, or anything risking the Pi's data. Never handle or store passwords.
- Do not weaken or delete tests, or overwrite `validation_logs/`.
- Do not claim Pi results from x86 runs.
- After each task, update `README.md` and `ARISE_STATUS_REPORT.md`; the report is append-only.
- Keep personal email addresses out of repository files.
