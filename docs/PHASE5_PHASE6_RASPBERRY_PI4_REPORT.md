# Phase 5 and 6 on Raspberry Pi 4: status

**Nothing in Phase 5 or 6 has been built or run on the Pi.**

## Observed on the Pi (Pi 4 Model B 8 GB, Debian 13 aarch64)

| Item | Status |
|---|---|
| TinyLlama with llama.cpp alone, without ARISE | PASS (throttled: 3.4 tokens/s) |
| Power supply | FAIL: under-voltage recurring on 2026-12-17 and 2026-12-18 |
| Memory cgroup | BLOCKED: disabled on the kernel command line |

## ARISE validation

| Item | Status |
|---|---|
| Native ARM64 build | PENDING |
| Daemon startup, lifecycle | NOT TESTED |
| Service installation and state | PENDING approval |
| TinyLlama managed by ARISE | NOT TESTED (x86: PASS) |
| Fault injection and recovery | NOT TESTED |
| Predictive management and its overhead | NOT MEASURED |
| Soak test | BLOCKED by power |

## Procedure

1. Fit a 5.1 V / 3 A supply; `vcgencmd get_throttled` must read `0x0` after a reboot.
2. Put the reviewed commit on the Pi.
3. Build natively (no system CMake; use the portable one):

```bash
B=$HOME/edge-ai-baseline; C=$B/tools/cmake-3.31.6-linux-aarch64/bin
$C/cmake -S ~/ARISE-V2 -B ~/ARISE-V2/build -DARISE_FETCH_GTEST=ON -DARISE_LLAMA_CPP_DIR=$B/llama.cpp
$C/cmake --build ~/ARISE-V2/build -j2
$C/ctest --test-dir ~/ARISE-V2/build
~/ARISE-V2/scripts/predictive_eval.sh ~/ARISE-V2/build $B/models/tinyllama-1.1b-chat-v1.0.Q4_K_M.gguf ~/arise-eval observe 200
```

On the Pi's four cores one inference takes seconds, not milliseconds, so `horizon_s` and the timeouts in `configs/llm_workload.yaml` may need raising.

## Service

`systemd/arised.service.in` already exists (user `arise`, delegated cgroup, `Restart=on-failure`). It sets `ARISE_RESOURCE_ENFORCEMENT=required`, which needs the memory controller this Pi has disabled, so as written **activation would fail there**. Options: enable the controller (boot command line and reboot), or override that variable. Installing needs `sudo`. Nothing has been installed or enabled.
