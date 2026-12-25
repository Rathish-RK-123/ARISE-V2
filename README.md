# ARISE

**Adaptive Runtime for Inference Service Continuity at the Edge.**

> This page describes ARISE as the finished product it is being built to be. For what works today, see the [status report](ARISE_STATUS_REPORT.md).

AI on an edge board rarely fails in the lab. It fails in the field, after hours of continuous work, when the board heats up, power dips, memory runs short or a model crashes, and the service quietly gets worse. ARISE is a platform-independent runtime that prevents this. You declare the quality of service you need, and ARISE keeps inference within it: predicting trouble, trading the least important quality first, and recovering by itself.

![Animated ARISE control flow: workload, telemetry, risk assessment, policy, runtime action, recovery](docs/assets/arise-workflow.gif)

## Features

### Quality-of-service contracts
- **One YAML contract** states the rate, latency, accuracy, power and temperature limits of a workload.
- **You choose what matters most**: a priority order decides which limit is sacrificed first when they conflict.
- **Infeasible contracts are handled openly**: warn and use the lightest model, refuse to start, or degrade gracefully.

### Self-calibration
- **Measures your actual device** at deployment: latency percentiles, throughput, power and model switch time for every model variant.
- **Learns the board's thermal behaviour**, so no offline performance tables are needed.

### Predictive adaptation
- **Acts before the board throttles**, using a thermal model updated online from live readings.
- **Watches its own predictions** and recalibrates when they drift.
- **Forecasts CPU, memory and latency pressure** as well as temperature.

### Multi-lever degradation and recovery
- **Switch to a lighter model**, instantly, from preloaded sessions.
- **Lower the inference rate**.
- **Reduce the input resolution**.
- **Move to another execution backend**.
- **Emergency keep-alive** with an alert to the application.
- **Step back up automatically**, with dwell times that prevent flapping.

### Reliability and safety
- **Independent hardware safety layer** with a hard temperature trip and a watchdog.
- **Fault detection and diagnosis** with evidence and a probable cause.
- **Automatic recovery**: restart the backend or plugin, verify it with real inferences, and fall back to a safe degraded mode.
- **Plugin isolation**: a crashing or hanging model cannot take the runtime down.
- **Signed plugins** and a hardened system service.

### Multiple workloads
- **Run several AI workloads together**, scheduled by priority with fair sharing.
- **Kernel-enforced CPU and memory limits** through cgroup v2.

### Portable and extensible
- **Any workload**: vision, language models, speech, time series, anomaly detection, sensor fusion, robotics and reinforcement learning.
- **Any backend**: TensorFlow Lite, ONNX Runtime, OpenVINO, RKNN, llama.cpp, whisper.cpp and eSpeak NG.
- **Any Linux edge board**: Raspberry Pi 4, Jetson Nano, Rockchip RK3588 and x86, using CPU, GPU or NPU.
- **Stable plugin ABI and C++ runtime API**, so new workloads need no change to the core.

### Operations
- **Live status** from the `arise-status` command and event callbacks.
- **Prometheus metrics** and structured JSONL logs.
- **Install packages and a systemd service** for unattended deployment.

## How it works

1. **Declare.** Write the contract: models, limits and priorities.
2. **Calibrate.** ARISE measures the models and the board.
3. **Run.** Inference runs while sensors are sampled and the next temperature is predicted.
4. **Adapt.** When a limit is about to be broken, ARISE takes the least costly step that keeps the contract.
5. **Recover.** When conditions improve, full quality returns.

| State | Meaning |
|---|---|
| NOMINAL | Full quality |
| MODEL_ADAPTED | Lighter model |
| LIGHT_MODEL | Lightest model |
| RATE_REDUCED | Lightest model at a lower rate |
| EMERGENCY | Minimum keep-alive, application alerted |
| SHUTDOWN | Safe stop at the hardware limit |

## Engineering architecture

Two drawings of the target design. Click either one to open it full size.

### Sheet 1: system architecture

Where ARISE sits: workloads, the plugin interface, the runtime's modules, the execution engines, Linux and the hardware.

[![ARISE system architecture in layers: workloads, plugin interface, runtime modules, execution engines, Linux and hardware](docs/assets/arise-architecture.svg)](docs/assets/arise-architecture.svg)

### Sheet 2: execution flow

From device boot to workload release, including activation checks, device selection, safety shutdown, recovery and adaptation.

[![ARISE execution flow chart from boot through registration, activation, inference, safety check, recovery, adaptation and release](docs/assets/arise-execution-flow.svg)](docs/assets/arise-execution-flow.svg)

## Architecture mind map

The whole system at a glance. For a zoomable full-size image, open [docs/assets/arise-mindmap.svg](docs/assets/arise-mindmap.svg).

```mermaid
mindmap
  root((ARISE))
    QoS contract
      Constraints
        Frame or request rate
        P99 latency
        Accuracy floor
        Power budget
        Temperature ceiling
      Priority order
      Model variants
      Degradation steps
      Dwell times
      Infeasible contract policy
    Calibration
      Warm up runs
      Latency percentiles
      Power per model
      Switch latency
      Thermal step load
      Stored profiles
    Sense
      Temperature
      Power
        INA219
        INA3221
      CPU frequency and load
      Memory pressure
      Inference latency
      Accuracy and rate
      Sensor health
    Predict
      RC thermal model
      Online RLS estimation
      Prediction health check
      Recalibration trigger
      CPU memory latency forecasts
    Decide
      Policy engine
        Constrained utility
        Priority ordered cascade
      State machine
        Nominal
        Model adapted
        Light model
        Rate reduced
        Emergency
        Shutdown
    Act
      Switch model
        Preloaded sessions
      Reduce rate
      Reduce resolution
      Switch backend
      Emergency alert
      Recover step by step
    Schedule
      Multiple workloads
      Priorities and fairness
      cgroup v2
        CPU quota
        CPU weight
        Memory limit
    Protect
      Hardware safety layer
        Independent thread
        Kernel trip point
        Watchdog
      Fault handling
        Detect
        Diagnose
        Restart backend
        Restart plugin
        Safe degraded mode
      Security
        Signed plugins
        Process isolation
        Hardened service
    Workloads
      Computer vision
      Language models
      Speech to text
      Text to speech
      Time series
      Anomaly detection
      NLP
      Sensor fusion
      Robotics
      Reinforcement learning
    Backends
      TensorFlow Lite
      ONNX Runtime
      OpenVINO
      RKNN
      llama.cpp
      whisper.cpp
      eSpeak NG
    Hardware
      Raspberry Pi 4
      Jetson Nano
      Rockchip RK3588
      x86 embedded
      CPU GPU NPU
    Developer and operator
      C plugin ABI
      C++ runtime API
      Event callbacks
      arise status CLI
      Prometheus metrics
      JSONL logs
      Install packages
      systemd service
```

## Terminal

Run `arised` in a terminal, or `arise-status --banner`, to see the ARISE banner. Set `ARISE_BANNER=0` to turn off the start-up banner and `NO_COLOR=1` for plain text. See [docs/ARISE_TERMINAL_BRANDING.md](docs/ARISE_TERMINAL_BRANDING.md).

![ARISE start-up banner on a Raspberry Pi 4: workloads, CPU / GPU-accelerator / memory diagram, detected hardware and the first daemon log lines](docs/assets/arise-terminal-pi4.png)

*Screenshot of `ARISE_BANNER=1 ./build/arised` on a Raspberry Pi 4 Model B (8 GB, aarch64). The `Accelerator` row shows the VideoCore DRM devices that were found; ARISE's backends run on the CPU. The warning below the banner is expected here: the default model is not installed, so the daemon arms but would refuse activation.*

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

## Handoff

Continuing the work? Start with [HANDOFF.md](HANDOFF.md).

Background reading: [reference books](docs/REFERENCES.md).
