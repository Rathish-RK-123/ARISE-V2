# ARISE

**Adaptive Runtime for Inference Service Continuity at the Edge.**

ARISE is a C++20 runtime for running AI inference on small Linux boards, built for the Raspberry Pi 4 first. Its daemon, `arised`, loads a model through a plugin, watches the board while the model runs, and **keeps the service running** when something goes wrong: it slows the workload when the board gets hot, restarts a crashed plugin, recovers from failed inference, and shuts down safely at the hard thermal limit.

You describe the workload and its limits in a YAML **QoS contract** (which model, how fast, how hot, what to give up first). ARISE does the rest.

![Animated ARISE control flow: workload, telemetry, risk assessment, policy, runtime action, recovery](docs/assets/arise-workflow.gif)

## Features

Marks: **(x86 only)** tested on the development laptop, not confirmed on the Pi. **(experimental)** off by default. **(partial)** has a stated gap. Full evidence is in the [status report](ARISE_STATUS_REPORT.md).

### Lifecycle and control
- **ARMED / ACTIVE lifecycle**: the daemon validates everything at start-up and holds no model or device until you activate it (`SIGUSR1`); `SIGUSR2` releases it, `SIGTERM` stops cleanly.
- **YAML QoS contract**: models, rate and latency constraints, temperature thresholds, degradation steps, recovery limits and isolation mode.
- **Calibration**: measures model latency before serving and stores the profiles in SQLite; calibration can be cancelled.

### Thermal and resource management
- **Temperature-driven state machine**: each plugin defines its own states, with escalation, recovery and dwell time.
- **Graceful degradation**: lowers the inference rate and notifies the plugin, then restores it when the board cools.
- **Model switching** for contracts with several models **(partial: not validated end to end)**.
- **Thermal predictor** **(partial: not calibrated for any board)**.
- **Hard safety trip** at 85 °C, independent of the policy (exit code 100).
- **cgroup v2 enforcement**: `cpu.max`, `cpu.weight` and `memory.max` with kernel read-back **(partial: memory limits not tested under pressure on the Pi)**.
- **Priority-aware CPU arbitration**: lower priorities are throttled first; equal priorities share fairly **(partial: one daemon runs one workload)**.

### Reliability
- **Fault detection** for inference, input, plugin, activation, resource and sensor faults, each with evidence and a probable cause (under-voltage is reported when predictive management is enabled).
- **Bounded, verified recovery**: slow down, restart the backend, restart the workload, then enter a safe `DEGRADED` state. Recovery counts only after successful inferences.
- **Process isolation** (`plugin_isolation: process`): a crashed or hung plugin cannot take the daemon down. Default is `in_process`.
- **Plugin integrity check** against a SHA-256 list **(partial: not a signature)**.
- **Sensor plausibility checks**: missing, out-of-range or jumping temperatures are caught; missing readings are reported as `null`, never invented.

### Plugins and AI backends
- **Stable C plugin ABI**: add a workload as a shared library without changing the daemon.
- **Included plugins**: see the table below.
- **Backends**: ONNX Runtime (default), llama.cpp, whisper.cpp (optional) and eSpeak NG. All run on the CPU.

### Forecasting and observability
- **Predictive management** **(experimental)**: forecasts CPU, memory, temperature and latency and scores every forecast. So far it is no better than "nothing changes".
- **`arise-status`** command, `status.json`, and a JSONL diagnostics history.
- **Hardware discovery**: CPU, GPU/NPU devices, memory, thermal and kernel capabilities (discovery only; inference is not GPU or NPU accelerated).
- **Terminal banner** showing the detected board.

### Deployment
- **Hardened systemd service** with cgroup delegation, automatic restart and a dedicated `arise` user.
- **CMake install and CPack packaging**, with a self-contained installed tree.
- **Native ARM64 build**, validated on a Raspberry Pi 4.

### Included workload plugins

| Plugin | Purpose | Runs on | Notes |
|---|---|---|---|
| `timeseries` | Forecasting (default contract) | ONNX Runtime | model and sample data included; run on the Pi |
| `llm` | Text generation | llama.cpp | TinyLlama run on the Pi; you supply the GGUF model |
| `anomaly` | Anomaly detection | ONNX Runtime | |
| `nlp` | Text processing | ONNX Runtime | |
| `rl` | Reinforcement-learning policy | ONNX Runtime | |
| `sensor_fusion` | Combine sensor readings | weighted fusion on CPU | |
| `cv` | Computer vision | ONNX Runtime | needs `-DARISE_USE_OPENCV=ON` and your models; camera output is currently discarded |
| `asr` | Speech to text | whisper.cpp | optional build; you supply the model |
| `tts` | Text to speech | eSpeak NG | |
| `robotics` | Robotics skeleton | none | no inference backend yet |

## Architecture mind map

The whole system at a glance. For a zoomable full-size image, open [docs/assets/arise-mindmap.svg](docs/assets/arise-mindmap.svg).

```mermaid
mindmap
  root((ARISE))
    Inputs
      QoS contract in YAML
        Workload type and models
        Rate latency quality limits
        Temperature thresholds
        Degradation steps
        Recovery limits
        Isolation mode
      Operator signals
        SIGUSR1 activate
        SIGUSR2 release
        SIGTERM stop
      Board
        sysfs thermal zones
        hwmon
        vcgencmd
        Optional power sensors
        proc CPU and memory
    Core daemon arised
      Lifecycle
        ARMED
        ACTIVE
        DEGRADED
      Contract loader
      Calibration
        Latency profiles
        Thermal model
        SQLite store
      Inference loop
        Workload input
        Inference manager
        Action executor
      Event bus
      Logger
    Sense
      Sensor providers
        Temperature
        Power
        CPU frequency
        Throttle status
      Telemetry engine
      Sensor monitor
        Missing reading
        Out of range
        Sudden jump
      System sampler
    Decide
      Policy engine
        Thermal predictor
        Model choice
        Rate choice
        Recovery choice
      Mission state machine
        Per plugin state graph
        Escalation
        Recovery
        Dwell time
      Predictive manager
        Holt forecasts
        No change baseline
        Scorecard
        Optional adapt mode
    Act
      Lower inference rate
      Restore normal rate
      Switch model
      Notify plugin
      Resource arbiter
        Priorities
        CPU quota
        CPU weight
        Memory limit
        cgroup v2 read back
    Protect
      Safety layer
        Own thread
        85 C hard trip
        Exit code 100
      Fault manager
        Detect
        Correlate evidence
        Probable cause
        History in JSONL
      Recovery manager
        Reduce rate
        Restart backend
        Restart workload
        Safe degraded
        Verify by inference
    Plugins
      Plugin manager
        Discovery
        Version checks
        SHA 256 integrity list
      C ABI
        Lifecycle
        Health probe
        Input provider
        Actions
      Isolation
        In process default
        Worker process
          arise plugin host
          Socket protocol
          Timeouts and kill
          Automatic respawn
      Workloads
        Time series
        Language model
        Anomaly detection
        NLP
        Reinforcement learning
        Sensor fusion
        Computer vision
        Speech to text
        Text to speech
        Robotics skeleton
    Backends
      ONNX Runtime
      llama.cpp
      whisper.cpp
      eSpeak NG
    Observe
      arise status CLI
      status json
      Diagnostics log
      Metrics and health state
      Hardware inventory
      Terminal banner
    Deploy
      CMake build
      CPack packages
      systemd
        arised service
        arise slice
        Delegated cgroups
        arise user
      Targets
        Raspberry Pi 4 ARM64
        x86 64 Linux
```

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

- `include/arise/`: public C++ headers.
- `src/`: daemon, plugin loader and isolation (`wal/`), plugins (`plugins/`), backends, arbiter, diagnostics, predictive.
- `tests/`: GoogleTest suites and test plugins.
- `configs/`: QoS contracts. `systemd/`: service files. `models/`: small included models.
- `cmake/`, `scripts/`, `docs/`, `examples/`, `third_party/`: build modules, operational tooling and guidance.
