# Validation record

## Hardware

| | Used today |
|---|---|
| Machine | x86_64 laptop, 16 threads, 14 GiB RAM, 196 GB disk (146 GB free) |
| OS / kernel | Ubuntu 26.04.1, Linux 7.0.0-48 |
| Toolchain | GCC 15.2, CMake 4.2.3, systemd 259, ONNX Runtime 1.29.0 |
| Raspberry Pi 4 | **Not available. Not validated.** |

## Build

```bash
cmake -S . -B build -DARISE_FETCH_GTEST=ON     # GoogleTest is not installed here
cmake --build build -j8
```

| Build | Before | After |
|---|---|---|
| Default options | configure and build fail | succeed |
| `-DARISE_USE_WHISPERCPP=ON` | needed extra flags | succeeds with no extra flags |

## Test commands

```bash
# "sandbox": no devices, no network, read-only filesystem except the repo
ctest --test-dir build                          # wrapped in bwrap

# "delegated": cgroup and regression tests in a transient user scope
systemd-run --user --scope -p Delegate=yes bash <script>
#   script moves itself to <scope>/main, sets ARISE_CGROUP_TEST_ROOT=<scope>, runs:
#   ctest -R 'CGroup|ResourceArbiter|DelegatedCgroup|Stability'
```

## Results (x86)

| Run | Total | Passed | Failed | Skipped |
|---|---|---|---|---|
| Baseline, Whisper on (needed workaround flags) | 227 | 212 | 12 | 3 |
| After, default, sandbox | 206 | 191 | 10 | 5 |
| After, Whisper on, sandbox | 237 | 221 | 12 | 4 |
| After, default, delegated subset | 18 | 17 | 0 | 1 |
| After, Whisper on, delegated subset | 19 | 18 | 0 | 1 |

- With Whisper off, the 31 ASR tests are not built and one ASR runtime test is skipped.
- Four of the sandbox failures are cgroup tests hitting read-only `/sys`; they pass or skip in the delegated run.
- The other failures are the same as the baseline: missing `tiny_add.onnx`, `heavy.onnx`, `ggml-tiny.bin`, models expected under `/var/lib/arise`, and package files that were never built.
- Ten repeated parallel runs of the default build gave identical results.
- ThreadSanitizer on `arise_stability_test`: 9 passed, 1 skipped, 0 warnings. AddressSanitizer was not run.

Logs: `validation_logs/final/` and `validation_logs/baseline/` (kept on the laptop, not committed).

## Daemon lifecycle: `scripts/lifecycle_check.sh` (real daemon, real ONNX inference, x86)

| Check | Unmodified `c8d457e` | After | After, `NO_SUBGROUP=1` |
|---|---|---|---|
| Starts ARMED; no device node or model file held | pass | pass | pass |
| Repeated activate/release | **fail** (cycle 2) | pass (5) | pass (3) |
| No cgroup errors | **fail** | pass | pass |
| Threads released | not reached | pass | pass |
| SIGTERM while ACTIVE | not reached | exit 0 | exit 0 |
| SIGTERM during calibration | **segfault** | exit 0 | exit 0 |
| Fatal error exit status | **0** | 1 | 1 |
| Executor self-join | **deadlock** | none | none |
| systemd restart after failure | **no** | yes | yes |

The baseline run sets `thermal_test_duration_s: 1`; with the default 300 s it times out before reaching these checks. `NO_SUBGROUP=1` imitates systemd older than 254; it is not a test on such a system.

"No device held" was checked through file descriptors and memory maps, with a workload that uses no hardware. It does not show anything about camera or I²C workloads.

## Measurements (x86, time-series workload, resource enforcement on)

| Quantity | Measured |
|---|---|
| ARMED RSS / CPU / threads | 13.8 MB / 0.0–0.2% / 2 |
| ACTIVE RSS, first cycle | 48 MB |
| ARMED RSS after release | 41 MB, rising to 69 MB over 5 cycles; levelled near 93 MB in a 25-cycle run |
| ACTIVE CPU at 5 inferences/s | 65% of one core in the first runs, 115–124% in pre-commit reruns (cause of the difference unknown) |
| RSS growth over a 60 s soak (300 inferences) | 0.25–1.2 MB (2.7 MB in one 30 s run) |
| Activation to first inference | 0.17–0.20 s (6 samples) |
| Release | 0.03–0.18 s (6 samples) |
| Inference latency (352 samples) | median 4.0 ms, p95 4.9 ms |
| Temperature reading | 52–62 °C (laptop sensor) |
| Power reading | none; reported as `null` |
| Diagnostic check cost | about 4 ns per sample, 128 bytes of state (microbenchmark; excludes record writing) |

A 60 s soak is too short to rule out slow leaks.

**Raspberry Pi targets: none measured.** Do not carry these numbers over; CPU and latency will differ substantially on a Cortex-A72.

## Next commands (for you to run)

**1. On the laptop: copy the work to the Pi (it is not on GitHub until pushed)**
```bash
rsync -a --exclude build ~/Documents/ARISE-V2/ <user>@<pi-address>:ARISE-V2/
```

**2. On the Pi: record the platform (read-only)**
```bash
cat /proc/device-tree/model; echo; uname -srm
. /etc/os-release; echo "$PRETTY_NAME"
free -h; df -h ~
g++ --version | head -1; cmake --version | head -1; systemctl --version | head -1
cat /sys/fs/cgroup/cgroup.controllers
grep -H . /sys/class/thermal/thermal_zone*/type
```

You need CMake 3.28 or newer, so Raspberry Pi OS Bookworm (3.25) will not do; Trixie should. `memory` and `cpu` must appear in `cgroup.controllers`. If `memory` is missing, stop and tell me: enabling it means editing the boot command line, which is your decision.

**3. On the Pi: install build tools (changes the system)**
```bash
sudo apt install -y build-essential cmake git
```

**4. On the Pi: build, test, check the lifecycle (needs network for dependencies)**
```bash
cd ~/ARISE-V2 && mkdir -p validation_logs/pi
cmake -S . -B build -DARISE_FETCH_GTEST=ON -DCMAKE_BUILD_TYPE=Release 2>&1 | tee validation_logs/pi/configure.log
cmake --build build -j2 2>&1 | tee validation_logs/pi/build.log
ctest --test-dir build --output-on-failure 2>&1 | tee validation_logs/pi/ctest.log
SOAK=600 scripts/lifecycle_check.sh build validation_logs/pi/lifecycle 2>&1 | tee validation_logs/pi/lifecycle.txt
vcgencmd get_throttled; vcgencmd measure_temp
git checkout arise.log     # the daemon overwrites this tracked file when run from the repo
```

Send back `validation_logs/pi/`. Nothing above installs ARISE or changes boot settings. The lifecycle script runs as your own user in temporary units.

**Installing as a service** (`/usr`, `/etc`, `/var`, with `sudo`) should wait until step 4 passes. When you do, configure with all three paths, or the daemon will not find its models:
```bash
-DCMAKE_INSTALL_PREFIX=/usr -DCMAKE_INSTALL_SYSCONFDIR=/etc -DCMAKE_INSTALL_LOCALSTATEDIR=/var
```
This layout was checked with a staged install (`DESTDIR`), not a real one.
