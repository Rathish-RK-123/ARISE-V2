# Phase 3 acceptance evidence

## Scope and design

Phase 3 implements the published `Runtime` API from Appendix C of
`ARISE_v4_Reconstructed_Specification.pdf` without changing Frozen Core. The
new runtime is generic: contracts select model IDs and exact
`backend@target` pairs, while callers retain responsibility for constructing
workload inputs. There is no workload-type branch in Runtime.

The implementation provides:

- a thread-safe backend/target registry and exact selector parser;
- Linux sysfs accelerator discovery which never claims a discovered GPU/NPU
  has an executable backend;
- model preloading through the shared `resolve_model_file` mechanism;
- a real ONNX CPU factory only when ONNX Runtime is compiled in;
- a blocking `Start`, non-blocking `GetStatus`, asynchronous submit/wait/cancel
  APIs, bounded asynchronous callback delivery, explicit cancellation and
  terminal-state draining before teardown;
- contract-driven model selection, rate admission, escalation, dwell-based
  recovery, unavailable-telemetry shutdown, and explicit errors;
- an online, thread-safe three-parameter RLS RC thermal predictor. It uses the
  specified conservative `T + 5 C` forecast until it has enough real
  observations to identify the model.

Model calibration uses real caller-provided input tensors and real backend
inference. It refuses to calibrate if a caller has not supplied such inputs;
it does not synthesize a workload-specific input. The legacy daemon
composition remains available for Phase 2 compatibility. A deployment wishing
to use the new facade must supply its own workload input producer through the
generic Runtime API.

## Focused Phase 3 tests

`tests/phase3_runtime_test.cpp` adds six tests:

1. exact backend/target parsing and real ONNX factory creation;
2. Linux CPU/GPU/NPU inventory without fabricated execution claims;
3. RLS fallback, convergence, invalid-observation rejection, and concurrent
   reader/updater access;
4. refusal of no-input calibration and of an unregistered NPU target;
5. a real source-derived Go1 PPO ONNX lifecycle: preload, calibration,
   asynchronous control loop, slow callback isolation, model/rate adaptation,
   measured rate admission rejection, owned output data, recovery dwell, and
   sensor-loss shutdown;
6. repeated real session lifecycle RSS stability.

Focused command:

```sh
ctest --test-dir build --output-on-failure \
  -R 'Phase3|RuntimePhase3|BackendRegistryPhase3|HardwareInventoryPhase3|ThermalPredictorPhase3'
```

Result: **6/6 passed** (11.31 s).

## Full host verification

```sh
ctest --test-dir build --output-on-failure
```

Result: **185/185 passed**, including the prior 179-test Phase 2 baseline.
`git diff --check` passed, and no Frozen Core file has a diff:

- `src/fsm.cpp`
- `src/policy_engine.cpp`
- `src/safety.cpp`
- `src/telemetry.cpp`
- `src/contract.cpp`
- `include/arise/wal/workload_plugin.hpp`

The generic status CLI was also run against
`tests/fixtures/generic_rl_status.json`; it rendered workload, model, latency,
action dimension, and an arbitrary custom signal without a workload-specific
display branch.

## Sanitizers and ownership

The focused target was built with
`-fsanitize=address,leak -fno-omit-frame-pointer -g` and run with:

```sh
ASAN_OPTIONS=detect_leaks=1:halt_on_error=1:abort_on_error=1 \
  build-phase3-asan/tests/arise_runtime_test --gtest_color=no
```

All six tests executed, and there was no ARISE AddressSanitizer report. LSan
reported one direct **14-byte** allocation wholly inside the pinned prebuilt
`libonnxruntime.so.1.29.0` (build ID
`9dc172d7cc94579defbfc0e5b5948211230ee96b`), with no ARISE frame. This is the
same standalone, vendor-only limitation documented with the exact reproducer
and raw stack in `docs/onnxruntime_lsan_investigation.md`; no suppression,
ignorelist, disabled test, or expected-exit workaround was added.

The separate ASan-only execution used
`ASAN_OPTIONS=detect_leaks=0:halt_on_error=1:abort_on_error=1` and passed all
six tests with no address-safety finding. This does not replace the raw LSan
result above; it isolates address-safety validation from the documented vendor
leak report.

## AArch64 compilation

The AArch64 cross toolchain built `build-aarch64-final/arised` and the CV, TTS,
NLP, Time-Series, Anomaly, RL, Robotics, and Sensor Fusion plugins against the
ARM AArch64 ONNX Runtime package. `file` identified each result as `ELF 64-bit
LSB ... ARM aarch64`. The pinned Whisper configuration in `build-aarch64`
also rebuilt `arise_plugin_asr.so` as AArch64 ELF.

No Raspberry Pi, Jetson, RK3588, GPU, or NPU execution claim follows from that
cross-build. Physical hardware/telemetry/power validation remains pending.
