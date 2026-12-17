# Phase 5: testing

**All injected faults are simulated.** No hardware was failed or overheated.

## Tests

| Test | Count | What is real |
|---|---|---|
| `tests/fault_recovery_test.cpp` | 16 | logic with a fake clock; the real executor with a fake backend |
| `tests/recovery_daemon_test.cpp` | 8 | the real `arised`, signals and C ABI, with the test-only `fault_injection_plugin.cpp` |
| `scripts/lifecycle_check.sh` | 14 checks | real daemon, ONNX inference and cgroups; input loss is injected |

```bash
cmake -S . -B build -DARISE_FETCH_GTEST=ON && cmake --build build -j8
ctest --test-dir build -R '^(FaultModel|FaultManager|PressureMonitor|RecoveryPolicy|RecoveryManager|ExecutorRecovery|RecoveryDaemon)\.'
SOAK=60 scripts/lifecycle_check.sh build /tmp/arise-lifecycle
```

## Results on x86_64 (2026-12-17)

| Run | Result |
|---|---|
| New tests | 24 of 24 passed |
| Full suite, Whisper on, sandboxed (268) | 252 passed or skipped, 12 failed |
| Delegated cgroup and regression tests (20) | passed (1 skip) |
| Default build (Whisper off), new tests | 24 of 24 passed |
| Lifecycle check | all passed; +68 kB over a 60 s soak |
| ThreadSanitizer (fault, daemon, stability tests) | no reports |
| AddressSanitizer + UBSan (same) | one 14-byte leak allocated inside `libonnxruntime.so`; nothing else |

The 12 failures predate Phase 5: 4 cgroup tests hit the sandbox's read-only `/sys`; #72, 104, 110, 111, 114, 203, 204 and 223 need models, fixtures or packages not in the repository. Several older plugin tests only find their plugins in an in-tree build directory.

Not tested: real memory or CPU pressure (PSI uses fixture files), a long soak with repeated faults, a crashing backend, anything on ARM.

## Raspberry Pi 4 and Jetson Nano: PENDING

On a Pi, `scripts/pi/verify.sh` runs the whole suite (including the daemon recovery tests) and the lifecycle check natively. Then, by hand:

1. `arised` reaches ARMED; `kill -USR1` activates; inference runs.
2. `ARISE_OBSERVATION_DATA_PATH=<copy of the sample CSV>`: truncate the copy, expect recovery attempts, then ARMED with `DEGRADED`.
3. Restore the file, `kill -USR1`, expect inference again.
4. Leave it running for hours; watch RSS and `diagnostics.jsonl`.

The Jetson Nano's stock glibc is too old for the bundled ONNX Runtime, so it is not expected to build there without a different runtime.
