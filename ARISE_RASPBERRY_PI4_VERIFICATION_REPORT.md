# ARISE: Raspberry Pi 4 verification report

Date: 2026-12-17. Repository: `~/Documents/ARISE-V2` (https://github.com/Rathish-RK-123/ARISE-V2).

Labels: **PASS**, **FAIL**, **NOT TESTED**, **BLOCKED**, **PENDING**.

## 1. Executive summary

- **Raspberry Pi 4 verification is BLOCKED.** No Pi was reachable: no SSH target on this laptop, no Pi hostname resolved, and no neighbour had a Raspberry Pi network address. The shared network was not port-scanned.
- On x86_64, a real temperature reading triggered adaptation and the inference rate fell from 4.99 Hz to 1.0 Hz. It returned to 4.99 Hz after cooling in one of two runs.
- That was with the throttle limit **lowered** to the laptop's idle temperature. No thermal stress was created, and **no temperature reduction can be claimed**.
- **Current and power: NOT MEASURED.**
- Added: terminal banner, README animation, Pi scripts.

## 2. Hardware and OS

| | Raspberry Pi 4 | Machine actually used |
|---|---|---|
| Status | **BLOCKED** | x86_64 laptop |
| OS / kernel | unknown | Ubuntu 26.04.1, Linux 7.0.0-48 |
| CPU / RAM / disk | unknown | 16 threads, 14 GiB, 196 GB (146 GB free) |
| Toolchain | unknown | GCC 15.2, CMake 4.2.3, systemd 259 |
| Temperature sensor | unknown | `acpitz` |

## 3. Build

```bash
cmake -S . -B build -DARISE_FETCH_GTEST=ON
cmake --build build -j8
ctest --test-dir build --output-on-failure
```

On the Pi use `scripts/pi/verify.sh` (CMake 3.28+ required).

## 4. Test results

| Test | x86 | Pi |
|---|---|---|
| Default-options build | **PASS** | **BLOCKED** |
| Full suite, Whisper on, sandboxed (244 tests) | **FAIL**: 228 passed or skipped, 12 failed | **BLOCKED** |
| cgroup and regression tests, delegated (20) | **PASS**: 19 passed, 1 skipped | **BLOCKED** |
| Banner tests (6), thermal override test (1) | **PASS** | **BLOCKED** |
| ARM64 native build | **NOT TESTED** | **BLOCKED** |

The 12 failures match those from before today's work: 4 cgroup tests hit the sandbox's read-only `/sys` (they pass or skip when delegated); 8 need models, fixtures or packages that are not in the repository (#72, 104, 110, 111, 114, 203, 204, 223).

## 5. Lifecycle (`scripts/lifecycle_check.sh`, real daemon and ONNX inference)

| Check | x86 | Pi |
|---|---|---|
| ARMED holds no device or model | **PASS** | **PENDING** |
| 5 cycles of ARMED → ACTIVE → ARMED | **PASS** | **PENDING** |
| cgroup acquisition and release, threads released | **PASS** | **PENDING** |
| SIGTERM while ACTIVE and during calibration | **PASS** (exit 0) | **PENDING** |
| Fatal error exit status | **PASS** (1) | **PENDING** |
| systemd restart after failure | **PASS** | **PENDING** |
| 60 s soak | **PASS**: +1.2 MB, 300 inferences | **PENDING** |
| Camera or I²C resource release | **NOT TESTED** | **NOT TESTED** |

## 6. Thermal experiment

Procedure: `docs/RASPBERRY_PI4_VERIFICATION.md`. A = default limits; B/C = same binary, model and input with lowered limits. CPU quota off in both.

| Quantity (x86) | Run 1 (A 120 s, B 240 s) | Run 2 (A 90 s, B 180 s) |
|---|---|---|
| Idle temperature | 57 °C | 55 °C |
| Throttle / recover limit | 57 / 55 °C | 56 / 54 °C |
| Rise caused by the workload in A | 0 °C | under 3 °C |
| A: average / peak temperature | 57.1 / 58 °C | 55.8 / 56 °C |
| B+C: average / peak temperature | 55.0 / 57 °C | 55.3 / 56 °C |
| A: daemon CPU at about 5 Hz | 70% of a core | 131% of a core |
| B: daemon CPU at 1 Hz | about 14% | 27% |
| B: daemon CPU at 5 Hz after recovery | about 131% | no recovery |
| Average RSS, A / B+C | 49.6 / 49.3 MB | 49.0 / 49.1 MB |
| Inference rate, A → throttled | 4.99 → 1.0 Hz | 4.99 → 1.0 Hz |
| Detection latency | **NOT TESTED** | **NOT TESTED** |
| Adaptation latency (state change to slower cadence) | 1.0 s | 1.0 s |
| Current / power | **NOT MEASURED** | **NOT MEASURED** |

| Check | x86 | Pi |
|---|---|---|
| Adaptation triggered by a real sensor reading | **PASS** (lowered limit) | **PENDING** |
| Inference rate actually reduced | **PASS** | **PENDING** |
| Rate restored after cooling | **PASS** in run 1, **NOT TESTED** in run 2 | **PENDING** |
| Temperature reduced by ARISE | **NOT TESTED** (inconclusive) | **PENDING** |
| Adaptation at the real 74 °C limit | **NOT TESTED** | **NOT TESTED** |

Reading these figures:
- The temperature difference between A and B is within ordinary drift. The workload did not heat the machine, so it says nothing about ARISE.
- Detection latency could not be measured because the board was already at the limit when activated.
- Within a run, 1 Hz used about a fifth of the CPU of 5 Hz. The absolute 5 Hz figure varies between runs for an unknown reason, so do not compare across runs.
- Latency was derived from daemon logs; resolution is limited by the 200 ms loop.

## 7. Power measurement

**NOT MEASURED.** No current sensor or meter was available, and the software reads no power on this machine. For the Pi: put a USB-C inline meter or INA219/INA226 on the supply, log time-stamped readings during A and B, and compare averages and peaks. Temperature says nothing reliable about current.

## 8. Actual versus simulated

| Kind | What |
|---|---|
| Real, on x86 | Daemon lifecycle, signals, systemd restart, ONNX inference, temperature-triggered rate change and recovery |
| Injected or fake, in unit tests | Missing or faulty sensor, plugin degraded state, Pi and Jetson thermal zones |
| Real, on Raspberry Pi | **Nothing** |

## 9. Remaining bugs and limitations

Full list: `RASPBERRY_PI_ISSUES.md`. Most relevant:
- With resource enforcement on, the daemon is capped at one core.
- Loop rate is at most 5 Hz; this light workload may never reach 74 °C on a Pi.
- Contract `thermal_thresholds` are ignored by plugins.
- 5 Hz CPU use varies between runs; `health_state` stays `STARTING`.
- Fault diagnosis covers only the CPU temperature sensor.
- `validation_logs/` from the earlier work is already on GitHub (commit `08907e4`) and contains `/home/rk/...` paths. A pattern search found no keys, email or IP addresses.

## 10. Exact next steps

1. Connect the Pi and note its address.
2. `scripts/pi/deploy.sh <user>@<pi-address>`
3. `ssh -t <user>@<pi-address> 'cd ARISE-V2 && scripts/pi/verify.sh'`
4. Copy `validation_logs/pi/` back and update sections 2, 4, 5 and 6.

The verification run includes a 10-minute soak and a thermal experiment of up to about 35 minutes.

## 11. GitHub: commands for you to run

```bash
cd ~/Documents/ARISE-V2
git status
git add CMakeLists.txt README.md RASPBERRY_PI_ISSUES.md \
        src/main.cpp src/cli_status.cpp src/branding include/arise/branding \
        src/plugins/timeseries/timeseries_plugin.cpp \
        tests/CMakeLists.txt tests/stability_regression_test.cpp tests/banner_test.cpp \
        scripts/pi/deploy.sh scripts/pi/verify.sh scripts/pi/thermal_experiment.py \
        docs/assets/arise-workflow.gif docs/assets/make_workflow_gif.py \
        docs/RASPBERRY_PI4_VERIFICATION.md docs/ARISE_TERMINAL_BRANDING.md
git status
git commit -m "Add ARISE terminal branding and Raspberry Pi verification"
git push origin main
```

**Keep local:** `validation_logs/x86-lifecycle/`, `validation_logs/x86-lifecycle.txt`, `validation_logs/x86-thermal/`, `validation_logs/x86-thermal-2/`, and any future `validation_logs/pi/`. Do not use `git add -A` or `git add .`.

**Check `arise.log` before committing.** Running tests or the daemon from the repository rewrites this tracked file. If `git status` lists it, run `git checkout arise.log`.

This report is outside the repository and is not committed.
