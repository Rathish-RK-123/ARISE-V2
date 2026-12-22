# ARISE terminal branding

General ARISE identity, not tied to any board.

## Design

- ARISE wordmark, with a small processor beside it.
- Tux as the largest illustration (17 lines), an original ASCII drawing. Tux was created by Larry Ewing.
- Beside the penguin, a panel of the workloads ARISE manages (vision, LLM, ASR/TTS, NLP, time-series forecasting, anomaly detection, robotics/sensor fusion, reinforcement learning) above a CPU / GPU-accelerator / memory diagram. The CPU is drawn as the scheduler and is linked to the accelerator box and to memory.
- The accelerator box is honest: it reads `detected` or `not found` from what `detect_hardware()` actually finds (DRM devices under `/sys/class/drm`, `/dev/nvidia0`, `/dev/kfd`, `/dev/hailo0`, `/dev/apex_0`, `/dev/accel/accel0`), and `optional` only when no probe was run. A device node means hardware exists; the shipped inference backends run on the CPU, and the `Accelerator` row says so. A Raspberry Pi 4 normally shows a VideoCore (v3d/vc4) DRM device, which is not a CUDA GPU and is not used for inference.
- Restrained ANSI colour: cyan wordmark, white penguin, yellow beak and feet, dimmed supporting art.
- Plain ASCII, 72 columns wide. Narrower terminals get a one-line wordmark.

## Implementation

`include/arise/branding/banner.hpp` and `src/branding/banner.cpp` form a small static library with no dependencies and no runtime code. It reads no sensor, loads no plugin and activates nothing. Tests are in `tests/banner_test.cpp`.

## Commands

| Command | Result |
|---|---|
| `./build/arise-status --banner` | Banner, version, and the daemon's last reported state |
| `./build/arised configs/arise.yaml` in a terminal | Banner once, before the normal log |
| `ARISE_BANNER=0 ./build/arised ...` | No start-up banner |
| `NO_COLOR=1` or `TERM=dumb` | No colour |

The start-up banner prints only when standard output is a terminal, so services, pipes and log files are unaffected. `arise-status` without arguments behaves as before.

## What the status rows mean

Version, architecture and compiler come from the binary. Runtime state, workload, model, adaptation, health and CPU temperature come from `status.json`, and are shown only while an `arised` process exists. Missing values are omitted. "Reported" is the age of that file.

Limits: the process check does not confirm that the running daemon wrote that particular file. Diagnostic records are not shown; read `diagnostics.jsonl`.
