# Remaining bugs, blockers and risks

Updated 2026-12-18; the last section has the first Pi results and overrides older statements above it that say nothing has run on ARM. "Verify on Pi" marks things that cannot be settled on x86.

## Blockers for Pi deployment

| Issue | Detail |
|---|---|
| Nothing has run on ARM | No ARM build, test or measurement exists from this work |
| OS requirement | CMake 3.28+: Raspberry Pi OS Bookworm is too old. Build unverified on Trixie |
| Memory cgroup may be off | Reported disabled by default on Pi kernels (community sources). Activation requires it when enforcement is on. Verify on Pi |
| `cpu` controller in user units | The lifecycle script needs `cpu` and `memory` delegated to your user. Verify on Pi |
| Network needed to build | Dependencies are downloaded during configure |

## Likely to bite on a Pi

| Severity | Issue |
|---|---|
| High | **The whole daemon is capped to one core** in NOMINAL state (`ResourceArbiter`, quota 100000/100000) while ONNX Runtime uses 4 threads. In a rerun on x86 the kernel throttled it in 276 of 277 periods; usage still read 115% |
| High | Default RC thermal parameters are not calibrated for any board. The prediction health check can then add 5 °C to the reading and throttle early |
| Medium | Plugin thresholds are hardcoded; contract `thermal_thresholds` are ignored |
| Medium | `SafetyLayer` returns 0 °C when no sensor exists at all. The new monitor rate-limits and records it, but does not stop the workload |
| Medium | A single failed temperature read trips `SafetyLayer` (exit 100, no restart) |
| Medium | `vcgencmd` throttle reading for the `arise` service user is unverified |
| Medium | `SafetyLayer` still calls `std::exit` from its own thread on a thermal trip |

## Limits of today's fixes

- **Sensor diagnosis is partial**: CPU temperature missing, out of range or jumping. A stuck or slowly drifting sensor is not detected, and power and I²C faults are not diagnosed.
- **Diagnostic records** are appended to `/var/lib/arise/diagnostics.jsonl` without rotation.
- **Degradation** changes the loop rate and notifies the plugin. It has been observed in a unit test with a fake plugin, not by heating real hardware.
- **Model-switch notification** (`model_switch`) is corrected but has no dedicated test; the time-series workload has one model.
- **Cancellation** during calibration waits for the current inference, up to the 30 s timeout if a backend hangs.
- **RSS grows across activation cycles** (41 → 93 MB, then level over 25 cycles). The cause is not identified; allocator retention is a guess. Run many cycles on the Pi.
- **ONNX Runtime keeps background threads** after release (2 ARMED before first activation, 3–6 after).
- Only the time-series workload was run through the daemon.
- A daemon restarted by systemd comes back **ARMED**; with `autostart: false` it does not resume work by itself.
- **No watchdog**: a hung daemon is not restarted.
- **CPU use at 5 Hz varies between runs on x86** (about 70% to 130% of a core) while inference latency stays the same. Cause unknown.

## Still open from the audit (not in today's list)

- Plugin signature check is a stub; plugin search falls back to `./build` and `.`.
- Camera plugin discards inference outputs.
- Robotics has no backend; LLM backend is simulated; no GPU support.
- Native Debian package is labelled `amd64` even when built on ARM (`CMakeLists.txt`, CPack section). Do not use `cpack` output from the Pi without checking.
- Packages install test fixtures as data, and plugins read them by default.
- INA219 code writes to whatever answers at I²C address `0x40`.
- The logger truncates its log file at start, and in a source tree overwrites the tracked `arise.log`.
- Jetson Nano: the sensor fix is tested on a fake sysfs tree only; the glibc and toolchain blockers are unchanged.

## Test suite

- 8 failures with Whisper on, outside the sandbox-only cgroup ones, need files that are not in the repository (models, `tiny_add.onnx`, packages).
- Suites that share working-directory files are now serialised with a CTest `RESOURCE_LOCK`. The underlying shared paths remain.

`ARISE_ARM_FIRST_AUDIT.md` describes the code **before** these changes.

## Phase 5 (fault recovery): open items

- Nothing in Phase 5 has run on ARM.
- A hung synchronous backend is only reported; shutdown waits for it.
- A crashing plugin or backend still kills the daemon.
- A degraded workload does not make systemd restart the daemon; monitoring must check `health_state`.
- Cgroup memory-limit events are not monitored; PSI thresholds have not been tried against real pressure.
- No shipped plugin implements the optional health probe.

Since Phase 5, input and resource errors no longer exit the daemon.

## 2026-12-17/18: first Pi preparation, and Phase 6

- **Power supply inadequate.** Under-voltage recurs even at idle; during inference the CPU averaged 626 MHz of 1800. No Pi performance figure is valid until `vcgencmd get_throttled` reads `0x0`.
- **Memory cgroup disabled** (`cgroup_disable=memory`), so ARISE memory limits cannot be applied or validated.
- **Phase 5 and 6 have not been built or run on the Pi.**
- The language-model plugin cannot share a build with whisper.cpp: their two `ggml` versions collide and models fail to load.
- A forecast-driven slowdown lowers this workload's rate only; it cannot relieve pressure caused by other processes.

## 2026-12-18: first ARISE runs on the Pi

Full results: `ARISE_STATUS_REPORT.md` (sections 6.5 and 7.3). The power supply problem above is resolved, and ARISE (including Phases 5 and 6) now builds and runs on the Pi.

- **Memory cgroup still disabled**, so kernel limits are untested and `arised.service` cannot activate.
- **Cooling is inadequate**: 83.7 °C and the soft temperature limit during LLM inference.
- **Forecasting `adapt` mode misreads ARISE's own CPU load as pressure** on four cores. Keep `adapt: false`.
- Forecasts did not beat "no change" on the Pi either.
- The language-model plugin has no install rule and links llama.cpp by build path, so an installed service cannot run it.
- RSS across 40 activation cycles rose from 44 to 101 MB in widening steps; not proven to stop.
- Thermal adaptation with a 2 °C hysteresis band switches state repeatedly.

## 2026-12-21: x86 work on the items above (nothing run on a Pi)

Details and tests: `ARISE_STATUS_REPORT.md` section 5.

- **Fixed on x86, Pi unverified:** one-core CPU cap in NOMINAL state; forecasting `adapt` mode reading ARISE's own CPU as pressure; plugin crash killing the daemon and a hung backend blocking shutdown (both only with `plugin_isolation: process`); llama.cpp plugin install rule and automated test; installed `arised` unable to find ONNX Runtime or whisper.cpp libraries.
- **Mitigated, not solved:** RSS growth over activations. Isolated mode is flat; in-process mode still grows (`malloc_trim` after release roughly halves it).
- **Partly fixed:** plugin signature check is now a SHA-256 list, not a signature.
- **Still open:** memory cgroup disabled on the Pi; cooling; thermal predictor calibration; 2 °C hysteresis flapping; one daemon runs one workload.

