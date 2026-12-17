# Raspberry Pi 4: today's task status

Date: 2026-12-17. Base commit: `c8d457e` (`main`). These changes are not pushed.

**No Raspberry Pi was used.** All work ran on an x86_64 Ubuntu 26.04 laptop. "Done" below means done and tested on that laptop only.

## Phases

| Phase | Status |
|---|---|
| 1. Baseline | Done. Logs in `validation_logs/baseline/` |
| 2. Critical runtime stability | Done for all 10 items; items 8 and 9 have limits (below) |
| 3. Pi lifecycle validation | Script written and passing on x86. **Not run on a Pi** |
| 4. Self-diagnosis | One fault family: untrustworthy CPU temperature sensor. Tested with injected values only |
| 5. Measurements | x86 only. **No Pi measurements** |

## Priority items

| # | Item | Cause | Fix | Regression evidence |
|---|---|---|---|---|
| 1 | cgroup `EBUSY`, failed reactivation | Daemon was moved back into the delegated root, which cgroup v2 forbids | Return to the origin leaf; create a leaf when systemd < 254 put the daemon in the root | `CgroupReleaseAllowsReactivation`, lifecycle script |
| 2 | Executor self-join | Event callback called `stop()` on the executor thread | Callback only requests a halt; the owner joins | `FatalErrorInsideExecutorLoop…` |
| 3 | Fatal errors exit 0 | No exit code set for `FatalError` | Exit 1 (thermal 100 is preserved) | lifecycle script |
| 4 | SIGTERM ignored in calibration | Main thread blocked; 300 s thermal test with a no-op load | Calibration is cancellable; the meaningless thermal test is no longer run | `CalibrationCanBeCancelled`, lifecycle script |
| 5 | Memory growth per inference | Finished requests never removed | Keep the last 16 | `FinishedInferenceRequests…`, soak |
| 6 | State changed, rate did not | Policy set no rate for plugin states | Degraded states run at `min(min_rate, 2.5 Hz)` | `PluginDegradedState…` |
| 7 | Action names mismatched | `switch_model` vs `model_switch`; state actions never sent | Name corrected; state name is delivered to the plugin | `PluginDegradedState…` (state action only) |
| 8 | Jetson picks `PMIC-Die` | Hottest-zone fallback | Skip `PMIC-Die`, `thermal-fan-est`; know Jetson names | `ThermalZoneSelection…` (fake sysfs) |
| 9 | Invented readings | 5 W, 45 °C, and 0 for "missing" | Removed; validity flags; status reports `null` | `MissingReadings…`, `MissingTemperature…` |
| 10 | Default build and config fail | Missing includes, unguarded ASR, models not shipped | Plain `cmake` builds; default is time-series, CV moved to `configs/arise.cv.yaml` | clean build, staged install |

Also found and fixed:
- A shutdown hang in `ONNXEngine` and `LlamaEngine` (lost wake-up). The baseline test hung 1 time in 60; 0 in 200 after.
- Shared-file races that made the existing tests intermittent.

## Decisions you should check

1. **Default workload changed** from computer vision to time-series. Until you configure a data source it replays a sample CSV.
2. **The thermal step test no longer runs** in the daemon. It applied no load, so its fit was not usable. The policy uses the same default RC values that every run here ended up with anyway.
3. **Degraded rate ceiling of 2.5 Hz** is a value I chose. Tune it for your workload.
4. **C++ host interface gained** `WorkloadPlugin::execute_action`. The plugin C ABI is unchanged.

## Next priorities

1. Run the build, tests and lifecycle script on the Pi.
2. Confirm the memory cgroup controller and throttle reporting on the Pi.
3. Fix the items at the top of `RASPBERRY_PI_ISSUES.md`.

## References used

From `~/Documents/reference book for arsie/` (page numbers are PDF page indexes):

| Book | Used for |
|---|---|
| *The Linux Programming Interface* (Kerrisk, 2010), pp. 76, 575, 674, 1475 | Exit status convention; self-join deadlock |
| *C++ Concurrency in Action*, 2nd ed., p. 76 | Deadlock involving `join()` |
| *Making Embedded Systems*, 2nd ed., p. 185 | Watchdogs do not replace error handling (see issues list) |

All five books were readable. **None of them mentions cgroups**, so the cgroup fix rests on behaviour reproduced on the kernel here. *Linux Device Drivers* and *Linux Kernel Development* were not used. No dedicated fault-diagnosis book is in the folder.
