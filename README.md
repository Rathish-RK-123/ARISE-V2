# ARISE

ARISE is the Adaptive Runtime for Inference Service Continuity at the Edge: a C++20 daemon that runs an AI inference workload and lowers its intensity when the board is at risk.

![Animated ARISE control flow: workload, telemetry, risk assessment, policy, runtime action, recovery](docs/assets/arise-workflow.gif)

## How it works

1. A workload plugin and its model are validated at start-up. The daemon waits **ARMED**, holding no model or device, until it is explicitly activated (`SIGUSR1`). `SIGUSR2` releases the workload again.
2. While **ACTIVE**, telemetry samples the CPU temperature and checks that the sensor reading is plausible.
3. The plugin's state graph and `PolicyEngine` decide whether the thermal state calls for an adaptation.
4. The runtime applies it: it lowers the inference rate and notifies the plugin. Contracts with several models can also switch model (not validated end to end).
5. When the temperature falls below the recovery point, the normal rate returns.

## Predictive resource management (experimental)

Optionally ARISE forecasts CPU, memory, temperature and inference latency, checks each forecast against what happened, and can slow a non-critical workload when a limit is approaching. Off by default. On the loads tested so far the forecasts are no better than "nothing changes". See [resource management](docs/PHASE6_PREDICTIVE_RESOURCE_MANAGEMENT.md), [scheduling](docs/PHASE6_PREDICTIVE_SCHEDULING.md) and [testing](docs/PHASE5_PHASE6_TESTING.md).

## Language-model workload

`src/plugins/llm` runs a GGUF chat model on llama.cpp. Build llama.cpp (tag v1.2.0) as shared libraries, then configure ARISE with `-DARISE_LLAMA_CPP_DIR=<that checkout>` and use `configs/llm_workload.yaml`. It cannot be combined with `ARISE_USE_WHISPERCPP` or `ARISE_USE_LLAMACPP`.

## Fault diagnosis and recovery

ARISE detects inference, input, plugin, activation, resource and sensor faults, records them with evidence and a probable cause, and tries bounded recovery: slow down, reload the backend, restart the plugin. A recovery counts only after successful inferences verify it. If it fails, the workload is released and left ARMED and `DEGRADED`; the daemon keeps running. See [diagnosis](docs/PHASE5_FAULT_DIAGNOSIS.md), [recovery](docs/PHASE5_AUTONOMOUS_RECOVERY.md) and [testing](docs/PHASE5_TESTING.md).

**Validation status:** tested on x86_64 Linux and on a Raspberry Pi 4 (8 GB, Debian 13, 23 Dec 2026): kernel CPU quota, worker-only cgroup placement, process isolation under enforcement, the installed systemd service, real TinyLlama inference and fault recovery all ran on the board. Not yet validated on the Pi: kernel memory limits under pressure, a multi-hour cooled soak, power draw, ARM sanitizer builds, and plugin signatures (only a SHA-256 list exists). The thermal margin is thin (about 83 to 84 C peak against an 85 C trip), and forecasting gives no measured benefit, so it stays off. See [the status report](ARISE_STATUS_REPORT.md), the single authoritative record of what is implemented, tested and validated.

## Plugin isolation and integrity

Set `plugin_isolation: process` in the contract (or `ARISE_PLUGIN_ISOLATION=process`) to run each plugin in its own worker process. A plugin crash or hang then cannot take the daemon down, shutdown does not wait for a hung backend, and releasing the workload returns all of its memory. The default is `in_process`. Plugins are checked against a SHA-256 list (`<plugin dir>/trusted.sha256`, written by `cmake --install`). This detects a modified plugin; it is not a signature. See [plugin isolation](docs/PLUGIN_ISOLATION.md).

## Terminal

Run `arised` in a terminal, or `arise-status --banner`, to see the ARISE banner. Set `ARISE_BANNER=0` to turn off the start-up banner and `NO_COLOR=1` for plain text. See [docs/ARISE_TERMINAL_BRANDING.md](docs/ARISE_TERMINAL_BRANDING.md).

![ARISE start-up banner on a Raspberry Pi 4: workloads, CPU / GPU-accelerator / memory diagram, detected hardware and the first daemon log lines](docs/assets/arise-terminal-pi4.png)

*Screenshot of `ARISE_BANNER=1 ./build/arised` on a Raspberry Pi 4 Model B (8 GB, aarch64). The `Accelerator` row shows the VideoCore DRM devices that were found; ARISE's backends run on the CPU. The warning below the banner is expected here: the default model is not installed, so the daemon arms but would refuse activation.*

## Raspberry Pi validation

Commands for the checks that need `sudo` on a Raspberry Pi 4 (memory cgroup, installed service, TTS packages), with results saved on the Pi, are in [scripts/pi/SUDO_VALIDATION_COMMANDS.md](scripts/pi/SUDO_VALIDATION_COMMANDS.md) (also as a PDF). They were run on 23 Dec 2026; the results are in `validation_logs/pi/20261223-0110-sudo-validation/` and summarised in the [status report](ARISE_STATUS_REPORT.md). To create the ONNX test fixtures that are not in the repository, run `python3 scripts/make_test_fixtures.py`.

## Prerequisites

Ubuntu 24.04 with CMake 3.28+, a C++20 compiler, and optionally `libgtest-dev`, `clang-format`, `clang-tidy`, and Doxygen. Raspberry Pi 4 (Linux ARM64) is the target platform.

## Build

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

When GoogleTest is not installed, configure with `-DARISE_FETCH_GTEST=ON` to obtain it, or install the Ubuntu package. Quality tools are optional: use `cmake --build build --target format-check`, `-DARISE_ENABLE_CLANG_TIDY=ON`, and `cmake --build build --target docs` when available.

## Install and package

```bash
cmake --install build --prefix /usr/local
cpack --config build/CPackConfig.cmake
```

The `arised` executable and a hardened systemd unit are installed. Enable it with `systemctl enable --now arised` after installation.

## Layout

- `include/`: public C++ API headers.
- `src/`: daemon executable entry point.
- `tests/`: GoogleTest-based checks.
- `cmake/`: reusable build, dependency, tooling, docs, and packaging modules.
- `configs/`, `systemd/`: deployment assets.
- `docs/`, `examples/`, `third_party/`, `scripts/`: project guidance and operational tooling.
