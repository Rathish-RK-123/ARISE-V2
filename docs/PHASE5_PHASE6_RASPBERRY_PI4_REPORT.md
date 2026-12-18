# Phase 5 and 6 on Raspberry Pi 4

Measured on 2026-12-18 on a Pi 4 Model B Rev 1.5 (8 GB, Debian 13 aarch64, kernel 6.18, GCC 14.2), at commit `e9579fd`. Every number here is from the Pi. x86 results are in [PHASE5_PHASE6_TESTING.md](PHASE5_PHASE6_TESTING.md). Injected faults and CPU load are **simulated**. Raw logs are in `validation_logs/pi/` (not committed).

## Summary

| Item | Status |
|---|---|
| Native ARM64 build | PASS, no source changes needed (44 min at `-j2`) |
| Unit tests (252) | FAIL: 233 passed, 13 failed, 6 skipped (causes below) |
| Delegated cgroup tests (19) | FAIL: 14 passed, 3 failed, 2 skipped (memory controller) |
| Lifecycle with required enforcement | BLOCKED: memory controller disabled, activation is refused |
| Lifecycle with enforcement **off** | PASS, including a 600 s soak and 40 activate/release cycles |
| Thermal adaptation experiment | PASS |
| TinyLlama managed by ARISE | PASS (enforcement off) |
| Fault detection and recovery | PASS for the simulated faults in the tests |
| Predictive forecasting | Runs; **no skill over "no change"** |
| Predictive `adapt` mode | FAIL: reacts to ARISE's own load (below); leave it off |
| Kernel resource limits | NOT TESTED |
| Service installation | NOT TESTED, nothing installed or enabled |
| Power draw | NOT MEASURED (no sensor) |

## Power and temperature

Under-voltage is **resolved**: no under-voltage events in the kernel log and no under-voltage bits in `get_throttled` through all runs.

**Cooling is inadequate for sustained inference.** llama.cpp alone reached 83.7 °C and the firmware applied its soft temperature limit (`throttled=0x80008`). Later runs carry the "has occurred" bits `0xe0000`. All LLM latency figures are affected by temperature.

## Unit test failures

| Tests | Cause |
|---|---|
| 72, 104, 110, 111 | model files not present in the clone |
| 113, 114, 116–118, 173 | TTS voice model not present |
| 161, 162 (and delegated 109, 162, 207) | no memory controller |
| 192 | x86_64 release packages not built |

Three further failures found here were real and are fixed in `e9579fd`: with a redirected sensor tree, `vcgencmd` still supplied the host temperature, so removing the sensor did not trip the thermal fail-safe in the test; `/dev` lookups leaked into mock GPU discovery the same way. Behaviour with the real `/sys` is unchanged.

## Lifecycle (enforcement off, ONNX time-series workload)

`ENFORCEMENT=off scripts/lifecycle_check.sh`: ARMED 17 MB and 2 threads; 600 s soak with 2999 inferences, +128 kB, 131.5 % CPU (of 400 %), 65 °C; SIGTERM clean in ACTIVE, calibration and degraded states; lost input ends ARMED after recovery gives up; fatal error exits 1; transient systemd unit restarts it.

ARMED memory rises over repeated activation: 44 MB after cycle 1, 87 MB after cycle 8, 94 MB at cycle 12, 101 MB at cycles 25–40, in roughly 6.8 MB steps that get further apart. x86 shows the same start. It looks like allocator arenas, but 40 cycles do not prove it stops.

## TinyLlama 1.1B Q4_K_M

| | llama.cpp alone | Managed by ARISE |
|---|---|---|
| Generation | 5.2–5.8 tokens/s | 16 tokens in 4.8–6.6 s end to end |
| Prompt evaluation | 12.0–12.9 tokens/s | not measured |
| Model load | 15.2 s cold, 0.35 s cached | first inference 16.6–19.5 s after activation (load and calibration) |
| Memory | 673 MB peak RSS | 695–698 MB ACTIVE; 28–42 MB after release; 16 MB before first use |
| Threads | 4 inference | 10 ACTIVE, 2 ARMED |

Three activate/release cycles, exit status 0. Under-voltage throttling previously held the standalone rate to 3.4 tokens/s.

Above 78 °C ARISE moved `NOMINAL → REDUCE_TOKENS`, lowered the rate to the contract minimum (one inference per 20 s), recorded `THERMAL_LIMIT`, and the chip cooled to about 67 °C. The existing thermal predictor is not calibrated for this workload and fell back to its conservative estimate, with warnings.

## Thermal experiment

Deliberately low thresholds (57/55 °C) on the ONNX workload, no firmware throttling.

| | without adaptation (600 s) | with adaptation (900 s) |
|---|---|---|
| Average / peak °C | 61.2 / 66.2 | 55.4 / 58.4 |
| Daemon CPU | 135 % | 50 % |
| Rate | 5 Hz | 1 Hz while reduced |

Adaptation latency 1.0 s. With only a 2 °C band the state flapped many times; a wider band would be needed in use.

## Forecasting and adaptation

TinyLlama, observe mode. MAE at the end of each run, ARISE forecast / "no change":

| Run | CPU % | Temperature °C | Latency ms |
|---|---|---|---|
| steady, 180 s | 58.5 / 58.1 | 3.94 / 3.89 | 1139 / 805 |
| load pulses, 270 s | 39.2 / 36.6 | 2.55 / 2.50 | 4081 / 2696 |
| load ramp, 270 s | 44.0 / 44.5 | 2.18 / 2.11 | 4400 / 3124 |

No metric is usefully better than the baseline. These are single runs.

Adapt mode, load pulses: two slowdowns (levels 1 and 2) within the first seconds of inference, both recorded as `pressure_not_observed`, and it never relaxed from level 2. TinyLlama's four threads use all four cores, so the CPU rule reads ARISE's own work as pressure; heat from that work kept conditions from ever being calm for long. Scoring pauses while slowed, so no CPU, memory or temperature forecast was checked in that run. `adapt` defaults to `false`; keep it off on this board until the CPU signal can separate ARISE's load from other load.

**Overhead:** one forecasting step costs 0.26 ms of CPU (2000 steps, full history, twice), once per second: about 0.03 % of one core. Its memory use was not measured separately.

## Kernel enforcement and the service (not done, needs approval)

- The firmware passes `cgroup_disable=memory`. Enabling it means adding `cgroup_enable=memory` to the single line in `/boot/firmware/cmdline.txt` and rebooting. A malformed line can stop the Pi booting, so keep a copy that can be restored from another computer.
- `arised.service` requires enforcement, so it cannot activate until then.
- The service cannot run TinyLlama as packaged: `arise_plugin_llm` has no install rule, and it links llama.cpp under `/home/pi`, which `ProtectHome=yes` hides.
- Installing needs `sudo` and creates the `arise` user and `/etc/arise`, `/var/lib/arise`.

## Reproduce

```bash
B=$HOME/edge-ai-baseline; C=$B/tools/cmake-3.31.6-linux-aarch64/bin
$C/cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DARISE_FETCH_GTEST=ON -DARISE_LLAMA_CPP_DIR=$B/llama.cpp
$C/cmake --build build -j2
PATH=$C:$PATH scripts/pi/verify.sh
ENFORCEMENT=off SOAK=600 scripts/lifecycle_check.sh build validation_logs/pi/lifecycle-unenforced
scripts/predictive_eval.sh build $B/models/tinyllama-1.1b-chat-v1.0.Q4_K_M.gguf validation_logs/pi/eval observe 270 pulses
```

## Still not tested

Real memory pressure, kernel limits, the installed service, multiple workloads in one daemon, soaks longer than 10 minutes, a soak with TinyLlama, a cooled board.
