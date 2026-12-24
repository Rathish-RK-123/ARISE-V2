# ARISE-V2 handoff for a new AI assistant

Updated 24 Dec 2026. This file is written so that an assistant with no earlier context can start working. It summarises; [ARISE_STATUS_REPORT.md](ARISE_STATUS_REPORT.md) is the authoritative record and wins if they disagree.

## 1. Read this before anything else

1. **`README.md` describes the target product, not the code.** The owner asked for this. Its features (for example TensorFlow Lite, OpenVINO, RKNN, signed plugins, Prometheus metrics, a six-state cascade) are goals. Never report a feature as working because the README lists it. Check the source and the report, sections 4, 5 and 11.
2. **Never claim a Raspberry Pi result from an x86 run.**
3. **The owner pushes to GitHub.** Commit locally; give them the command.
4. **The status report is append-only.** Correct a wrong statement by adding a dated note, not by editing it.

## 2. The project in plain words

AI running non-stop on a small board gets hot, runs short of memory, or crashes, and the service quietly degrades. ARISE (Adaptive Runtime for Inference Service Continuity at the Edge) is a C++20 daemon, `arised`, that runs an inference workload, watches the board, slows the workload when it is at risk, and recovers from faults. Target: Raspberry Pi 4 (Linux, ARM64); also runs on x86_64 Linux.

The owner is Rathish K (RK). The research specification is `ARISE_v4_Reconstructed_Specification.pdf` (July 2025). It is the design intent; the code differs from it in many places.

## 3. How it works

### Lifecycle

| Step | What happens |
|---|---|
| Start | Loads the YAML contract and finds the plugin for its `workload_type` |
| ARMED | Validated but idle: no model, device or calibration |
| ACTIVE (`SIGUSR1`, or `autostart: true`) | Acquires resources, loads the model, calibrates, runs the inference loop |
| Release (`SIGUSR2`) | Frees everything, back to ARMED |
| Failed recovery | Workload released, ARMED and `DEGRADED`; the daemon stays up |
| Stop (`SIGTERM`) | Releases and exits 0. Fatal error exits 1; thermal trip exits 100 |

The lifecycle state (ARMED/ACTIVE) is separate from the thermal state (for example NOMINAL, REDUCE_INFERENCE_FREQUENCY, EMERGENCY), which each plugin defines in its own state graph.

### Control flow

```
sensors -> TelemetryEngine -> PolicyEngine -> MissionFSM -> ActionExecutor -> plugin -> backend
              |                    ^                            |
         SafetyLayer        PredictiveManager        ResourceArbiter -> cgroup v2
         (exit 100)           (optional)             FaultManager -> RecoveryManager
```

## 4. Where the code is

| Area | Files |
|---|---|
| Daemon start-up and main loop | `src/main.cpp` |
| Inference loop, adaptation, `status.json` | `src/action_executor.cpp` |
| Contract parsing | `src/contract.cpp`, `include/arise/contract.hpp` |
| Policy and state machine | `src/policy_engine.cpp`, `src/fsm.cpp` |
| Calibration and thermal model | `src/calibration.cpp`, `src/thermal_predictor.cpp` |
| Safety, telemetry, sensors | `src/safety.cpp`, `src/telemetry.cpp`, `src/sensors/` |
| Plugin ABI (public, do not change without approval) | `include/arise/wal/plugin_abi.h` |
| Plugin loading and process isolation | `src/wal/` |
| Plugins (10) | `src/plugins/<name>/` |
| Backends | `src/backend/`, `src/onnx_engine.cpp`, `src/inference_manager.cpp` |
| cgroup limits | `src/arbiter/`, `include/arise/arbiter/` |
| Fault diagnosis and recovery | `src/diagnostics/` |
| Forecasting | `src/predictive/` |
| Tests | `tests/` (GoogleTest) |
| Contracts, service files, scripts | `configs/`, `systemd/`, `scripts/` |

Plugins: `timeseries` (default, model included), `llm` (llama.cpp), `anomaly`, `nlp`, `rl`, `sensor_fusion`, `cv` (needs OpenCV), `asr` (whisper.cpp), `tts` (eSpeak NG), `robotics` (no backend yet).

Other binaries: `arise-status` (reads status), `arise-plugin-host` (isolated worker), `arise-arbiterd` (demonstration with two hard-coded tenants), `arise-fsm-cascade-demo`.

## 5. Build, run, test

### Build and test

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DARISE_FETCH_GTEST=ON
cmake --build build --parallel
python3 scripts/make_test_fixtures.py
ctest --test-dir build --output-on-failure
```

Some tests need a delegated cgroup scope, local models or built packages, so a plain run may show failures or skips. Compare with the report, section 6 and the update log.

### Run the daemon from the source tree

Checked on the x86 laptop on 24 Dec. Run from the repository root:

```bash
T=$(mktemp -d)
sed "s#/var/lib/arise/models#$PWD/models#" configs/arise.yaml > $T/arise.yaml
export ARISE_PLUGIN_DIR=$PWD/build ARISE_RUN_DIR=$T/run \
       ARISE_DIAGNOSTICS_PATH=$T/diagnostics.jsonl ARISE_RESOURCE_ENFORCEMENT=off \
       ARISE_OBSERVATION_DATA_PATH=$PWD/tests/fixtures/timeseries_jena_climate_512x7.csv
./build/arised $T/arise.yaml &
P=$!
sleep 3; kill -USR1 $P      # activate
sleep 20; ./build/arise-status
kill -USR2 $P; sleep 3      # release
kill -TERM $P; wait $P
```

`ARISE_RESOURCE_ENFORCEMENT=off` means no CPU or memory limits are applied or validated. A "Failed to read power" error is expected on a machine without a power sensor.

### Useful settings

| Setting | Meaning |
|---|---|
| `plugin_isolation: process` / `ARISE_PLUGIN_ISOLATION` | Run the plugin in a worker process (default `in_process`) |
| `ARISE_RESOURCE_ENFORCEMENT=required` | Refuse to activate without cgroup limits (the service default) |
| `ARISE_RELEASE_GRACE_MS` | Wait before killing a hung worker (10000) |
| `ARISE_PLUGIN_TRUST_FILE` | SHA-256 list of allowed plugins |
| `ARISE_BANNER=0`, `NO_COLOR=1` | Quieter terminal output |

The language-model plugin needs `-DARISE_LLAMA_CPP_DIR=<llama.cpp v1.2.0 with shared libraries>` and `configs/llm_workload.yaml`. It cannot be built together with whisper.cpp (their `ggml` copies collide).

## 6. Where the project stands

### Works, and ran on the Raspberry Pi 4

Lifecycle, safety trip, fault recovery, process isolation (real TinyLlama kill and hang), two daemons side by side, plugin integrity list, kernel CPU quota, worker-only cgroup placement, installed systemd service.

Last full Pi run (23 Dec): 289 passed, 2 failed (need a Whisper model and built packages), 12 skipped. The full suite has not been run since; later commits change documentation only.

### Not validated or weak

- Pi: memory limits under pressure, multi-hour cooled soak, power draw, ARM sanitizer builds, Whisper and CV workloads.
- Worker memory growth failed the 4 MB check in 2 of 4 enforced runs. Cause unexplained.
- Thermal margin is thin: TinyLlama peaks near 84 C against the 85 C trip.
- Thermal predictor is not calibrated; thermal states flap.
- Forecasting is no better than "nothing changes"; keep `adapt: false`.
- Plugin signatures are not implemented. One daemon runs one workload.

### Bugs confirmed in the source on 23 Dec, not fixed

- A native ARM `.deb` is labelled `amd64`: `arm64` is set only when cross-compiling (`CMakeLists.txt`, CPack section).
- The logger truncates its log at start and, in a source tree, can overwrite the tracked `arise.log` (`src/logger.cpp`).
- Plugin search falls back to `./build` and `.` (`src/main.cpp`, `src/wal/plugin_manager.cpp`).

## 7. What to do next

Suggested order; ask the owner what they want first.

1. Fix the three bugs above (laptop only).
2. Cool the Pi, then run a long soak and test memory limits under pressure.
3. Calibrate the thermal predictor and reduce state flapping.
4. Explain the worker memory-growth variance.
5. Close gaps towards the README: real plugin signatures, more backends, multiple workloads in one daemon.

## 8. Working with the owner

- Messages are short and may have typos. "continue" means carry on with the next open item.
- Ask before `sudo`, package installs, boot or service changes, or anything risking the Pi's data. Never ask for, handle or store passwords.
- No amend, rebase, force-push or author rewrite without approval.
- Do not weaken or delete tests, or overwrite `validation_logs/`.
- Label simulated faults and loads. Do not mark incomplete work as complete.
- After each task, update `README.md` if needed and add a dated entry to the status report.
- Keep personal email addresses out of repository files and outside services. Commit with the GitHub no-reply address already in `git config`, with no AI attribution trailer.
- `agents.md` holds the engineering rules: production-quality C++20, RAII, thread safety, unit tests for public components, no placeholders or TODOs, no public interface changes without approval.

## 9. Repository and Raspberry Pi

- Branch `main`, remote `origin` (`github.com:Rathish-RK-123/ARISE-V2`).
- Keep the two local `backup/...` branches unpushed; they hold pre-rewrite history.
- Commit hashes in older report entries predate a history rewrite on 22 Dec.
- Pi access, deployment by git bundle and the checklist: report, section 10. Check the Pi's `HEAD` before deploying.
- On 23 Dec `arised.service` was left installed, stopped and disabled, and `cgroup_enable=memory` was added to `/boot/firmware/cmdline.txt`. Undo steps: `scripts/pi/SUDO_VALIDATION_COMMANDS.md`.

## 10. Where to read more

| Question | File |
|---|---|
| What is done, tested, pending | `ARISE_STATUS_REPORT.md` |
| Isolation and integrity design | `docs/PLUGIN_ISOLATION.md` |
| Fault diagnosis and recovery | `docs/PHASE5_*.md` |
| Forecasting | `docs/PHASE6_*.md` |
| Older issue list (partly outdated) | `RASPBERRY_PI_ISSUES.md` |
