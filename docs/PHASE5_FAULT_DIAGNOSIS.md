# Phase 5: fault detection and diagnosis

Status: implemented and tested on x86_64. **Not validated on Raspberry Pi 4 or Jetson Nano.**

## Architecture

| Responsibility | Where |
|---|---|
| Fault types | `include/arise/diagnostics/fault.hpp` |
| Detection points | `ActionExecutor` (inference, input, resource control, stall watchdog, health probe, sensor, thermal state), `main.cpp` (activation, release) |
| Duplicate suppression, correlation, history | `FaultManager` |
| Kernel pressure (PSI) | `PressureMonitor` |
| Which recovery to try | `PolicyEngine::select_recovery` |
| Running and verifying recovery | `RecoveryManager`, `RecoveryVerifier` (see [PHASE5_AUTONOMOUS_RECOVERY.md](PHASE5_AUTONOMOUS_RECOVERY.md)) |

## Faults

| Fault | Category | Severity | Auto-recovery | Detected from |
|---|---|---|---|---|
| `INFERENCE_FAILURE` | Inference | Recoverable | yes | backend returns failure |
| `INFERENCE_TIMEOUT` | Inference | Recoverable | yes | asynchronous wait expires, or a call returns after the limit |
| `BACKEND_FAILURE` | Backend | Recoverable | yes | submission fails, or no usable model |
| `INPUT_UNAVAILABLE` | Plugin | Recoverable | yes | input provider error |
| `PLUGIN_EXECUTION` | Plugin | Recoverable | yes | exception during input or inference |
| `PLUGIN_UNHEALTHY` | Plugin | Recoverable | yes | optional health probe fails three times, or during verification |
| `ALLOCATION_FAILURE` | Memory | Recoverable | yes | `std::bad_alloc`, or an allocation message from the backend |
| `ACTIVATION_FAILURE` | Lifecycle | Recoverable | bounded retry | acquire, start, model load or calibration fails |
| `EXECUTION_STALLED` | CPU | Critical | **no** | no result within the limit |
| `RESOURCE_CONTROL_FAILURE` | Resource | Critical | **no** | required cgroup limits cannot be set or applied |
| `RELEASE_FAILURE` | Lifecycle | Critical | **no** | plugin stop or release fails (daemon still exits, so the kernel frees resources) |
| `MEMORY_PRESSURE` | Memory | Warning | no | PSI `some avg10` ≥ 10 for 5 samples |
| `CPU_PRESSURE` | CPU | Warning | no | PSI `some avg10` ≥ 60 for 5 samples |
| `THERMAL_LIMIT` | Thermal | Warning | handled by thermal policy | policy state leaves NOMINAL |
| `THERMAL_SENSOR` | Hardware | Critical | handled by sensor monitor | missing, out of range or jumping readings |
| `UNDER_VOLTAGE` | Hardware | Warning | no | Raspberry Pi firmware alarm; checked only when `predictive.enabled` |
| `UNKNOWN` | Unknown | Unknown | no | anything else |

One continuing condition is one fault: repeats raise a counter instead of adding records.

## Correlation and confidence

Rules match a fault against signals seen in the previous 60 seconds.

| Fault | Signals | Probable cause |
|---|---|---|
| Inference failure | memory pressure, allocation failure | memory pressure affecting inference |
| Inference timeout | CPU pressure, memory pressure | resource contention delaying inference |
| Inference timeout | thermal adaptation | thermal degradation slowing inference |
| Backend failure | recent timeouts, memory pressure | backend degradation after repeated delays |
| Activation failure | resource acquisition error | resource acquisition blocked activation |

Confidence is the number of independent supporting signals: none, `low` (1), `medium` (2 or more). There is no "high": co-occurrence does not prove cause. With no signal the cause is reported as unknown. A fault is what was observed; a probable cause is an inference.

## History

JSON lines in `/var/lib/arise/diagnostics.jsonl` (override with `ARISE_DIAGNOSTICS_PATH`): detections with evidence, planned and started actions, verification results, attempts and elapsed time. Rotated at 1 MiB with one backup. Sensor records from the earlier monitor share the file.

## Not detected

Cgroup `memory.events` limit violations, CPU quota violations (the daemon is throttled by design), plugin initialisation failure before ARMED (start-up still fails), and I²C faults. Power problems are seen only as the under-voltage alarm.
