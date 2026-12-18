# Phase 5 and 6 testing

Injected faults and CPU load are **simulated**. Phase 5 detail is in [PHASE5_TESTING.md](PHASE5_TESTING.md).

Raspberry Pi results are kept separately in [PHASE5_PHASE6_RASPBERRY_PI4_REPORT.md](PHASE5_PHASE6_RASPBERRY_PI4_REPORT.md).

## x86_64 results (2026-12-18)

| Run | Result |
|---|---|
| Phase 6 unit tests (`arise_predictive_test`) | 14 of 14 passed |
| Daemon tests, including slowdown and recovery together | 9 of 9 passed |
| Phase 5 logic and executor tests | 16 of 16 passed |
| Full suite, Whisper on, sandboxed (283) | 12 failures, the same ones as before Phase 5 |
| Full suite after the Pi fixes, not sandboxed (283) | 11 failures, all in that set |
| Delegated cgroup and regression tests (20) | passed |
| Lifecycle check, 60 s soak | passed; +356 kB |
| ThreadSanitizer | no reports |
| AddressSanitizer + UBSan | one 14-byte leak inside `libonnxruntime.so` |
| ARISE running TinyLlama (default build, plugin) | loads on activation (about 1.1 GB), infers in about 630 ms, releases to 28 MB |

The llama.cpp plugin has **no automated test**; it was checked by these runs. Forecast accuracy and the effect of adaptation are in [PHASE6_PREDICTIVE_RESOURCE_MANAGEMENT.md](PHASE6_PREDICTIVE_RESOURCE_MANAGEMENT.md) and [PHASE6_PREDICTIVE_SCHEDULING.md](PHASE6_PREDICTIVE_SCHEDULING.md).

```bash
ctest --test-dir build -R 'Forecast|Scheduler|ProactivePolicy|Predictive|SystemSampler|Recovery'
scripts/predictive_eval.sh BUILD MODEL.gguf OUT adapt 200 pulses
```

Not tested: real memory pressure, long soaks, multiple workloads in one daemon.
