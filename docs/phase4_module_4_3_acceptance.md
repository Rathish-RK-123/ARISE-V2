# ARISE VERSION 2 — Phase 4.3 Production Observability & Monitoring Acceptance Document

## 1. Overview
Phase 4.3 implements structured logging, generic runtime metrics, daemon health state derivation, bounded status persistence, and non-blocking observability export for ARISE VERSION 2.

## 2. Architecture & Design
- **Structured Logging (`include/arise/observability.hpp`, `src/observability.cpp`)**:
  - `StructuredLogEvent` encapsulates microsecond timestamp, log level, `DaemonHealthState`, workload ID, model ID, backend name, target state, event name, error code, thermal/power telemetry, and cgroup enforcement status.
  - Flushes immediately on `info` level and above to stdout/journald while remaining non-blocking on critical runtime loops.

- **Daemon Health Model**:
  - Exposes 7 explicit health states: `STARTING`, `HEALTHY`, `DEGRADED`, `RESOURCE_CONSTRAINED`, `HARDWARE_LIMITED`, `ERROR`, `STOPPING`.
  - Derived dynamically from system telemetry (thermal warning thresholds, hardware throttling flags, cgroup enforcement errors, and recovery actions).

- **Generic Metrics Collection**:
  - Captures total inferences, error counts, cancellations, adaptations, recoveries, average latency (ms), thermal/power state, and memory/CPU metrics.
  - Generates domain-agnostic metric snapshots rendered directly in `/run/arise/status.json` and consumed by `arise-status`.

- **Bounded Persistence**:
  - Maintains ring-buffer event history bounded to `kMaxLogHistory = 100`.
  - Handles missing directories, unwriteable paths, and disk-full scenarios safely without throwing exceptions or blocking inference loops.

## 3. Verification & Testing Evidence
- **CTest Verification**: **100% CTest Passed (213/213)** including 5 dedicated observability unit tests in `arise_observability_test`.
- **Delegated CGroup Enforcement**: Verified via transient systemd user unit (`systemd-run --user --property=Delegate=yes --property=DelegateSubgroup=main`).
- **Frozen Core Protection**: `fsm.cpp/hpp`, `safety.cpp/hpp`, `policy_engine.cpp/hpp`, `telemetry.cpp/hpp`, `contract.cpp/hpp`, `workload_plugin.hpp` remain **100% UNMUTATED (0 changes)**.
