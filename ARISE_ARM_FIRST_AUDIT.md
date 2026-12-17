# ARISE V2: ARM-First Technical Audit

- **Audit date:** 2026-12-17
- **Commit audited:** `c8d457e` on `main`, clean tree
- **Scope:** audit only. No existing file was changed; this report is the only file added.
- **Targets:** Raspberry Pi 4 and Jetson Nano (ARM64 Linux). x86 is excluded from the roadmap.

## How to read this report

| Tag | Meaning |
|---|---|
| **[RAN]** | Reproduced by executing code during this audit |
| **[READ]** | Established by reading the source |
| **[EXT]** | External platform fact (web source or vendor knowledge), not checked on a board |
| **[REC]** | Recommendation or judgement |

Statuses: **Implemented**, **Untested** (implemented, not adequately tested), **Partial**, **Mocked**, **Stub**, **Missing**, **Unverified** (platform-dependent).

**Audit host limits.** x86_64 Ubuntu, GCC 15.2, CMake 4.2.3, ONNX Runtime 1.29.0, in a sandbox without camera or I2C. **Nothing here is ARM validation.** No ARM board, ARM toolchain or emulator was available. Coverage limit: `arised` was run end to end with one workload (time-series) only; test sources and some documents were sampled rather than read line by line.

---

## A. Executive Summary

**Maturity: an early prototype with several good components that do not yet work together as a runtime.** [REC]

What is real:
- A C ABI plugin system with `dlopen` loading and nine plugins.
- ONNX Runtime CPU inference, and whisper.cpp and eSpeak NG backends.
- A careful cgroup v2 manager with kernel read-back.
- An ARMED state that holds no model or device [RAN].
- A large test suite, mostly exercising real code.

What breaks the central promise:

| # | Finding | Evidence |
|---|---|---|
| 1 | **Deactivation fails with resource enforcement on (the shipped setting), and the next activation terminates the daemon.** Detach and cgroup removal return `EBUSY`; the daemon stays capped in the tenant cgroup; reactivation fails with `Operation not supported`. | [RAN] delegated systemd scope; `CGroupManager::detach_process` (`src/arbiter/cgroup_manager.cpp:357`) |
| 2 | **Fatal errors exit with status 0**, so `Restart=on-failure` never restarts the service. | [RAN]; `src/main.cpp:171-179` |
| 3 | **The executor deadlocks on its own fatal/shutdown event** (`Resource deadlock avoided`, a thread joining itself). | [RAN] `ActionExecutor::stop` (`src/action_executor.cpp:133`), subscriber at `:51` |
| 4 | **Thermal adaptation does nothing for the non-CV plugin run.** The FSM moved to `REDUCE_INFERENCE_FREQUENCY`; the rate stayed 5.00/s. | [RAN]; `src/policy_engine.cpp` knows only fixed state names |
| 5 | **Plugins are never told to adapt.** The executor calls `switch_model`; the registry holds `model_switch`, `rate_change`, `quality_scale`, `generic_kv`. | [READ] `src/action_executor.cpp:179`, `src/wal/plugin_manager.cpp:441-444` |
| 6 | **Memory grows without bound**, about 18–22 KB per inference (time-series model). At 5/s that is roughly 8 GB per day. | [RAN] `ONNXEngine::all_requests_`; same pattern in the plugin bridge |
| 7 | **Jetson Nano would likely trip thermal shutdown at once**: the sensor picker selects the hottest zone, and `PMIC-Die` reads a fixed 100 °C. | [RAN] on a simulated sysfs tree; [EXT] for the fixed value |
| 8 | **A default install cannot start**: `configs/arise.yaml` names models that are not shipped. | [RAN] exit 1, `file not found: /var/lib/arise/data/heavy.onnx` |
| 9 | **The default build fails.** | [RAN] section I |
| 10 | **No hardware self-diagnosis exists** beyond temperature thresholds. | [READ] section H |

The repository's `PROJECT_STATUS.md` states "Software Implementation & Integration: 100%" and "zero memory leaks in ARISE code". Findings 1–6 and the test results in section I do not support either statement. That document describes commit `9c10ebb`, one commit behind the audited HEAD.

### Readiness (engineering estimates, not measurements)

| Target | Estimate | Main reason |
|---|---|---|
| Raspberry Pi 4 | **~30%** | CPU path is plausible; lifecycle, adaptation, power sensing and OS prerequisites are not |
| Jetson Nano | **~10%** | Stock JetPack cannot build or load the stack; no GPU support at all |
| ARM distro portability | **Low** | Only very recent distributions meet the build and service requirements |

---

## B. Existing Architecture

### Layout

| Path | Contents |
|---|---|
| `include/arise/`, `src/` | Core, runtime, daemon, backends, HAL, arbiter |
| `include/arise/wal/`, `src/wal/`, `src/plugins/` | ABI, plugin manager, nine plugins |
| `tests/` | GoogleTest suite and fixtures |
| `configs/`, `systemd/`, `packaging/`, `init/`, `scripts/` | Deployment |
| `models/` | About 68 MB: anomaly, NLP, RL, sensor fusion, time-series. No CV or Whisper models |
| `docs/`, root `*.md`, `*.txt` | Design and status documents, plus working clutter (`git_diff.txt`, `conversation_export.md`, logs, `__pycache__`) |

There is no CI configuration. `third_party/README.md` says third-party source is not vendored, but `src/third_party/sqlite3.c` is.

### The two runtimes (the key architectural fact) [READ]

| | `arise::Runtime` (`src/runtime.cpp`) | `arised` (`src/main.cpp`) |
|---|---|---|
| Used by | Tests only | The installed service |
| Plugins / WAL | No | Yes |
| Backends | `BackendRegistry` (`onnx`, `whisper`, `espeak`, all `@cpu`) | `plugin->create_backend()` |
| Lifecycle | `WorkloadLifecycle`, submit/wait/cancel | Hand-written ARMED/ACTIVE in `main` |
| Thermal prediction | RLS predictor | Static RC fit in `CalibrationModule` |
| Control | Own state function, fixed model-name states | `MissionFSM` + `PolicyEngine` + `ActionExecutor` |

`runtime.cpp` is compiled into `arised` but never used by it. Passing `Runtime` tests say nothing about the service's behaviour.

### Daemon data path

```
contract YAML -> ContractParser -> PluginManager (dlopen) -> ARMED
   SIGUSR1 -> ACTIVE: SafetyLayer, sensors, backend, models, calibration,
              MissionFSM + PolicyEngine, ResourceArbiter (optional), ActionExecutor
   ActionExecutor loop: telemetry -> policy -> cgroup limits -> model switch -> infer
```

### Workload-agnostic and CV coupling

The plugin ABI is genuinely workload-neutral. The core is not yet:
- `PolicyEngine` acts only on `NOMINAL`, `MODEL_ADAPTED`, `LIGHT_MODEL`, `RATE_REDUCED`, `EMERGENCY`, `SHUTDOWN`.
- `ContractParser` defaults to workload type `cv` and backend `tflite`; neither exists.
- `CameraPipeline` is a parameter of `ActionExecutor`.
- The shipped unit and default config assume computer vision.

---

## C. Implementation Status Matrix

### Runtime core

| Subsystem | Existing implementation | Status | Evidence | Remaining work |
|---|---|---|---|---|
| Runtime daemon | `src/main.cpp` | Partial | Findings 1–3; one workload per process. Tests: `integration_runtime_loop_test` | Fix lifecycle and exit codes; supervise failures |
| Embedded runtime | `src/runtime.cpp` | Untested / unused by daemon | 11 tests in `phase3_runtime_test` | Merge with daemon path or declare it a separate library |
| Lifecycle manager | `WorkloadLifecycle`, plus separate logic in `main` | Partial | Two implementations | Use one in the daemon |
| ARMED/ACTIVE | `src/main.cpp:186-375`, SIGUSR1/2 | Partial | ARMED: 15 MB, 2 threads, 4 fds [RAN]. Release leaves cgroup and memory behind | Complete release; recover to ARMED on activation failure |
| WAL | `plugin_abi.h`, `workload_plugin.hpp` | Partial | Resource profile, metrics, QoS hints exposed but never consumed | Consume or remove |
| Plugin manager | `src/wal/plugin_manager.cpp` | Partial | Synchronous submit, ignored timeout, cosmetic cancel, unbounded request map | Bounded async execution |
| Dynamic loading | `dlopen`/`dlsym`, version checks | Implemented | `plugin_manager_test`, `bad_plugin_*` | Trusted paths |
| Stable C ABI | API v2 / ABI v1 | Untested | Version and symbol rejection tested; no cross-version compatibility test | ABI policy and test |
| Backend abstraction | `IBackendEngine`, `BackendRegistry` | Partial | Daemon asks the plugin for one backend for all models (`main.cpp:245`) | Per-model backend selection by the core |
| Resource manager | `CGroupManager` | Implemented (create/limit), Partial (release) | Integration tests pass when delegated [RAN] | Fix detach and re-activation |
| Resource arbiter | `resource_arbiter.hpp` | Partial | CPU quota only; fixed thresholds; nominal cap is **one core**; rewrites every tick | Contract-driven budgets, memory limits |
| `arise-arbiterd` | `src/arbiter/arbiterd_main.cpp` | Mocked | Two hardcoded tenants and temperatures | Remove from packages or make real |
| PolicyEngine | `src/policy_engine.cpp` | Partial | Findings 4; `policy_test` | Drive actions from plugin state graph |
| MissionFSM | `src/fsm.cpp` | Untested for plugins | Thresholds hardcoded in each plugin; contract thresholds ignored | Contract-driven thresholds |
| SafetyLayer | `src/safety.cpp` | Partial | Fixed 85 °C; returns 0.0 with no sensor (fail-open); `std::exit` from a thread; `hardware_trip_c` unused | Fail-safe, configurable, orderly stop |
| Action executor | `src/action_executor.cpp` | Partial | Findings 3, 5; minimum 200 ms period caps rate at 5/s | Dispatch plugin actions; honour rates |
| Cancellation | `ONNXEngine`, `WhisperEngine`, bridge | Partial | Whisper has an abort callback; ONNX does not interrupt `Run`; bridge only flips a flag | `RunOptions::SetTerminate`, async bridge |
| Recovery | FSM recovery edges only | Missing for faults | An inference error is logged and the loop continues; activation errors end the process | Retry, reload, restart policy |
| Configuration | `ContractParser`, `config_resolution` | Implemented, with traps | `config_resolution_test`, `contract_calibration_test`. Unused fields: `degradation_steps`, `priority_order`, `register_kernel_trip` | Reject or honour every field |
| Calibration | `src/calibration.cpp` | Partial | Substitutes **5 W and 45 °C** when sensors are absent; stress function is a no-op; fit was singular in every run [RAN]; blocks signals [RAN] | No invented data; interruptible |
| Persistence | `persist_to_sqlite` | Stub (never called) | No caller | Call it, and reload at start |
| Logging | `src/logger.cpp` (spdlog) | Partial | Truncates `/var/log/arise/arise.log` on every start | Append, rotate, journal priorities |
| IPC / API | `status.json`, `arise-status`, signals | Partial | No socket or D-Bus; `total_errors` and `total_adaptations` are never recorded | Control socket |

### Backends, HAL and platform

| Subsystem | Existing implementation | Status | Evidence | Remaining work |
|---|---|---|---|---|
| ONNX Runtime CPU | `src/onnx_engine.cpp` | Partial | Real inference; 4 threads fixed; leak; synthetic output if built without ONNX (`:284`) | Fix leak; remove synthetic path |
| whisper.cpp | `whisper_engine.cpp` | Untested here | No model in repo; `use_gpu=false` | Ship a model fetch step |
| eSpeak NG | `espeak_engine.cpp` | Untested here | Real `dlopen` of `libespeak-ng.so.1` | Independent TTS test |
| llama.cpp / LLM | `llama_engine.cpp` | **Mocked** | Fake handle `0x1234`, fixed reply, claims GPU | Implement or remove |
| GPU / CUDA | none | **Missing** | No execution provider anywhere | Section E |
| NPU | name-based discovery only | Missing | `accelerator_inventory.cpp` | Not needed for Pi 4 or Nano |
| Workload adapters | `include/arise/adapters/` | Stub | Sleep-based, unused | Remove |
| Temperature, frequency | `sensor_provider.cpp` | Unverified | Finding 7 | Board adapters |
| Power | INA219; INA3221 stubs | Partial / Stub | `read_power()` always `nullopt` for both `*CapabilityProvider` classes | Section D, E |
| Memory, CPU discovery | `HardwareDiscoveryManager` | Partial | Inventory only; no runtime memory monitoring | Add PSI / `MemAvailable` telemetry |
| Camera | CV plugin V4L2 | Partial | Real capture; **outputs discarded** (0 bytes) [RAN]; no post-processing | Fix bridge |
| systemd | `systemd/arised.service.in` | Unverified | Needs systemd ≥ 254; no watchdog or `Type=notify` | Section F |
| OpenRC / SysV | `init/` | Unverified | Exit 100 not handled in OpenRC; paths differ from CMake install | Test or drop |
| Packaging | CPack DEB/TGZ/RPM | Partial | Section F | Section F |

---

## D. Raspberry Pi 4 Readiness: ~30% (estimate)

### Expected to work (needs proof on the board)
- ONNX CPU inference for the time-series and anomaly style models.
- Plugin loading and the ARMED state.
- CPU temperature through the `cpu-thermal` zone.
- cgroup CPU limits on activation.

### Missing or broken
- All findings in section A except 7.
- **Power:** a Pi 4 has no on-board power meter [EXT]. Only an external INA219 works, and `src/ina219_provider.cpp` hardcodes `/dev/i2c-1` and address `0x40`, writes a calibration register without checking the device identity, and assumes 2 mW per bit regardless of shunt. The `arise` service user is not given the `i2c` group. Without a sensor the log gets an error every 200 ms and calibration uses a made-up 5 W.
- **Throttling:** `vcgencmd` is run through `popen` and `PATH`; its device access for the service user is unverified.
- **GPIO:** no support.
- **I²C diagnostics:** no bus health, scan, timeout or recovery handling.
- **Memory:** no memory budget; `memory.max` is never finite.

### OS prerequisites
| Raspberry Pi OS | systemd / CMake | Outcome |
|---|---|---|
| Bookworm | 252 / 3.25 [EXT] | CMake too old; `DelegateSubgroup=` not supported, so resource enforcement is expected to fail |
| Trixie | newer than 254 / newer than 3.28 [EXT] | Viable target; build unverified |

The memory cgroup controller is reported to be disabled by default on Raspberry Pi kernels [EXT, community sources]. `ResourceArbiter::register_tenant` requires it, so activation would fail until `cgroup_enable=memory` is added to `cmdline.txt`. Verify first. Source: [cgroup memory on Raspberry Pi OS](https://cdn.jsdelivr.net/npm/signalk-container@1.20.5/doc/cgroup-memory-on-raspberry-pi-os.md).

### Physical tests required
1. Native build and full `ctest`.
2. Twenty ARMED→ACTIVE→ARMED cycles under the real unit, checking cgroup, memory, threads and fds.
3. 24-hour run watching RSS.
4. Heat soak: throttle onset, FSM transitions, actual rate reduction, recovery.
5. Missing and failing thermal or INA219 sensor.
6. SIGTERM during calibration; kill and restart; power cut.

---

## E. Jetson Nano Readiness: ~10% (estimate)

Jetson Nano is not "a Pi with a GPU" for this code base.

| Blocker | Detail |
|---|---|
| glibc | The pinned aarch64 ONNX Runtime 1.29.0 requires **GLIBC_2.28** [RAN, `readelf` on the release library]. JetPack 4.6 (Ubuntu 18.04) has 2.27 [EXT]. `CMakeLists.txt` nevertheless declares `libc6 (>= 2.27)`. |
| Toolchain | Project needs CMake 3.28 and C++20 with `std::jthread`. Ubuntu 18.04 ships GCC 7 and CMake 3.10 [EXT]. |
| systemd and cgroups | Ubuntu 18.04 has systemd 237 [EXT]; `DelegateSubgroup=` needs 254. L4T kernel 4.9 cgroup v2 support is very limited [EXT, unverified here]. The manager supports v2 only. |
| Thermal | `SysfsThermalZoneProvider` knows none of the Nano zone names, falls back to the hottest zone and picks `PMIC-Die` = 100 °C [RAN, simulated tree: selected 100 °C while `CPU-therm` was 41 °C]. That exceeds the 85 °C limit. The fixed reading is reported by NVIDIA forum users and staff: [forum thread](https://forums.developer.nvidia.com/t/thermal-zone4-reports-100-degree-celcius/44422). |
| Power | The generic reader looks for hwmon `power1_input`. The Nano INA3221 is expected to expose different attributes, and `INA3221CapabilityProvider::read_power()` is a stub. |
| GPU | No CUDA or TensorRT provider, no GPU telemetry (load, memory, temperature, frequency), no GPU memory budget, `whisper` forced to CPU. |

**Decision needed first** [REC]: choose how to run on a 2019-era OS. Options: (a) a container or newer sysroot with a matching kernel story, (b) build ONNX Runtime and the toolchain against JetPack 4.6, (c) a community newer-Ubuntu image, accepting weaker CUDA support. GPU work depends on this choice, since CUDA on Nano stops at the JetPack 4.6 line [EXT].

**Physical tests required:** zone list and values; INA3221 sysfs paths; cgroup controllers on the chosen OS; GPU provider load and fallback; GPU thermal throttling; memory exhaustion with shared CPU/GPU RAM; all Pi tests.

---

## F. Linux Distribution Portability

| Issue | Evidence |
|---|---|
| `cmake_minimum_required(3.28)` excludes Debian 12, Ubuntu 22.04, Bookworm, Ubuntu 18.04 | `CMakeLists.txt:1` |
| Build downloads dependencies from the network; no offline or system-package path for ONNX Runtime | `cmake/Dependencies.cmake`, `CMakeLists.txt` |
| whisper.cpp download has no hash | `CMakeLists.txt` |
| ASR plugin builds even when Whisper is off | [RAN] |
| Test fixtures are installed as production data, and plugins read them as default input | `CMakeLists.txt:328` |
| Native Debian package is always labelled `amd64`, so a build on ARM is mislabelled | `CMakeLists.txt:396` [READ] |
| Cross toolchain hardcodes `/home/rk/toolchain-aarch64` (absent on this host) and uses `/usr/include` | `cmake/aarch64-toolchain.cmake` |
| Version is `0.1.0` in `project()` and `2.0.0` for CPack | `CMakeLists.txt` |
| Two conflicting systemd units (one runs as root from `/usr/local/bin`) | `systemd/`, `packaging/systemd/arise.service` |
| Install scripts configure but do not build, or only create directories | `scripts/install.sh`, `scripts/install_arise.sh` |
| `smoke_test.sh` copies fixtures that do not exist | `scripts/smoke_test.sh` |
| musl (Alpine) is implied by the OpenRC script but unsupported by the prebuilt ONNX Runtime | [EXT] |

**Needed to be installable across ARM distributions** [REC]: one build path with a documented minimum (compiler, CMake, glibc, systemd); optional system dependencies; a native `arm64` package; a fallback when the cgroup layout is unavailable that is explicit in status; board and distro specifics behind adapters; CI on ARM64.

Claims of an AArch64 cross-build in `docs/` were **not reproduced**.

---

## G. Workload-Agnostic Capability

A plugin existing is not the same as the runtime managing that workload.

| Workload | Backend | Input | Runs in `arised`? | Adapts? |
|---|---|---|---|---|
| Time-series | ONNX CPU, real | CSV replay | **Yes** [RAN] | No (rate unchanged) |
| Anomaly | ONNX CPU, real | First CSV row, repeated | Likely [READ] | Not expected |
| Sensor fusion | Weighted scalar sum | CSV replay | Likely | Not expected |
| NLP | ONNX CPU | Text from environment | Unverified | Not expected |
| RL policy | ONNX CPU | State file | Unverified | Not expected |
| CV | ONNX CPU | Live V4L2 | Unverified; **outputs are lost** | State names match only partly |
| ASR | whisper.cpp CPU | WAV replay, not a microphone | Unverified, needs model | `SWITCH_MODEL_SIZE` has no effect when a handle is passed |
| TTS | eSpeak NG | Text from environment | Unverified | Not expected |
| Robotics | **none** | none | **No**: `create_backend` returns null | No |
| LLM | **mock** | none | No plugin | No |

"Not expected" rests on findings 4 and 5: those plugins use their own state names and never receive actions.

- **Plugin independence:** good at the ABI, but plugins run in-process with no isolation, and the plugin manager and policy core carry workload assumptions.
- **Model load/unload:** works. All models are preloaded (`InferenceManager`), which is costly on 2–4 GB boards.
- **Model switching:** atomic pointer swap; safe in the single-executor design. Whisper's internal switch does not affect handle-based requests.
- **Backend switching and execution providers:** missing.
- **Multiple simultaneous workloads:** missing in the daemon.

---

## H. Hardware Health and Self-Diagnosis

| Capability | Present? | Inputs → algorithm → output | Cost | Validation |
|---|---|---|---|---|
| Thermal threshold trip | Yes | temperature → ≥ 85 °C → exit 100 | negligible, 1 Hz | `fsm_safety_test`, injected values |
| Thermal state machine | Yes | temperature → per-plugin thresholds and dwell → state | negligible | unit tests |
| RC thermal prediction | Partial | temp, power → offline 3-parameter least squares → T(+n) | O(samples) | unit tests; singular in every live run |
| RLS thermal prediction | `Runtime` only | temp, power → recursive least squares → T(+n) | O(1) | unit tests; not in daemon |
| Prediction residual check | Partial | predicted vs observed → mean error > 3 °C → conservative fallback | negligible | fired live [RAN]; no diagnosis results |
| Sensor drift | **Missing** | | | |
| Sensor noise | **Missing** | | | |
| Abnormal power | **Missing** | | | |
| Thermal anomaly classification | **Missing** | | | |
| I²C fault detection | **Missing** | read failure only yields `nullopt` | | |
| EWMA / CUSUM | **Missing** | | | |
| Cross-sensor consistency | **Missing** | | | |
| Evidence fusion, confidence | **Missing** | | | |
| Fault isolation | **Missing** | | | |
| Automatic recovery | **Missing** | | | |
| Diagnostic records | **Missing** | log lines only, truncated at start | | |
| Local-first operation | Yes | no network used at run time | | [READ] |

The anomaly and sensor-fusion **plugins** are user workloads, not ARISE self-diagnosis. [READ]

Note also that missing telemetry becomes `0.0` in `TelemetryEngine` (`src/telemetry.cpp:52,61`), which the policy reads as a cold, idle board. A health system must treat "unknown" as its own state.

---

## I. Testing and Reliability

### Build results [RAN]

| Build | Result |
|---|---|
| Plain configure on CMake 4.2 | Fails: yaml-cpp 0.8.0 policy minimum |
| With `-DCMAKE_POLICY_VERSION_MINIMUM=3.5`, defaults | Fails: `whisper.h` missing; missing `<cstdint>` (yaml-cpp) and `<algorithm>` (`hardware_discovery_test.cpp`) on GCC 15 |
| Plus `-DARISE_USE_WHISPERCPP=ON -DCMAKE_CXX_FLAGS="-include cstdint -include algorithm"` | Succeeds, 126 warnings |

The first two failures come partly from a toolchain newer than the project targets. The `whisper.h` failure does not.

### Test results [RAN], 227 tests

| Run | Passed | Failed | Skipped |
|---|---|---|---|
| Sandbox, read-only `/sys` | 212 | 12 | 3 |
| Combined, after rerunning cgroup tests in a delegated scope | **216** | **8** | **3** |

With the build directory outside the source tree, 39 tests failed: many tests locate fixtures relative to the working directory.

The 8 remaining failures:

| Tests | Cause |
|---|---|
| `ONNXEngineTest.LoadsRealModel…`, `…ZeroMockEndToEnd…` | `tests/fixtures/tiny_add.onnx` is excluded by `.gitignore` and was never committed |
| `…RefusesToFabricateInputs…` | Needs `tests/fixtures/heavy.onnx`, not in repo |
| `PluginOutputBridgeTest…` | Hardcodes models under `/var/lib/arise/models` |
| `WhisperEngineTest.Test1…`, ASR end-to-end | `ggml-tiny.bin` not in repo |
| TTS end-to-end | Also requires `models/ggml-tiny.bin`, although it tests eSpeak |
| `ProductionPackagingTest…` | Requires previously built `.deb`/`.tar.gz` for two architectures |

These are reproducibility defects, not proof that the features are broken. Skipped: two camera tests (no camera in sandbox) and the undelegated-permission test (inapplicable inside a delegated scope).

**Previously reported:** `PROJECT_STATUS.md` says 211/216 passed, 0 failed, 5 skipped. Not reproducible from a clean clone.

### Coverage

| Kind | State |
|---|---|
| Unit | Broad |
| Mocked | Telemetry, FSM/safety, hardware discovery and backend tests rely on injected values or fake sysfs, which is appropriate but proves nothing about boards |
| Integration | cgroup and runtime tests with real kernel and ONNX; no end-to-end daemon lifecycle test |
| Stress | A concurrent cgroup test only; no soak or load tests |
| Fault injection | Bad plugins and bad inputs; no sensor, I²C, backend-crash or out-of-memory injection |
| Hardware-dependent | Camera, sensors, INA219, throttling: unvalidated |
| ARM | **None** |

### Additional daemon probes [RAN]

| Probe | Result |
|---|---|
| Four activate/deactivate cycles, no enforcement | All succeeded; RSS 15 → 44, 51, 58, 65 MB after each release; fds 4 → 8–10 |
| Same with enforcement | First release fails `EBUSY`; second activation terminates the daemon |
| Input lost while ACTIVE | Deadlock exception, exit 0 |
| SIGTERM during calibration (300 s setting) | Still running 20 s later; had to be killed. systemd would kill it after its stop timeout |

The default thermal calibration is 300 s on **every** activation, during which the daemon ignores signals.

---

## J. Security and Stability

| Area | Finding | Severity |
|---|---|---|
| Plugin trust | `verify_plugin_signature` returns true unconditionally (`plugin_manager.cpp:611`) | High |
| Plugin search path | Falls back to `./build` and `.` (`plugin_manager.cpp:638-639`): a writable working directory becomes code execution | High |
| Plugin safety | In-process; a crash takes down the daemon; C++ exceptions are only partly contained at the ABI | High |
| Memory | Request maps never pruned; RSS grows per activation cycle | Critical |
| Concurrency | Self-join on fatal events; `std::exit` while other threads run | Critical |
| Signals | Not serviced during calibration | High |
| Resource ownership | Cgroup not released; backend wrapper holds a non-owning pointer to its plugin ("Hack for now") | High |
| Crash handling | Fatal errors exit 0; no watchdog | Critical |
| Safety defaults | No sensor reads as 0 °C; calibration invents readings | Critical |
| Device handling | INA219 register write to an unidentified I²C device | Medium |
| Service hardening | Non-root user, `NoNewPrivileges`, `ProtectSystem=strict` are good; no `MemoryMax`; `packaging/` unit runs as root | Medium |
| Output | `status.json` and log JSON are not escaped | Low |
| Secrets | A pattern search of tracked files found none | n/a |

---

## K. Critical Missing Components (ranked)

1. A reliable lifecycle: complete release, repeatable activation, deadlock-free shutdown, correct exit codes.
2. Working adaptation for any plugin: policy driven by the state graph, actions dispatched and applied.
3. Fail-safe telemetry: "unknown" handled explicitly, no invented values.
4. Bounded memory and asynchronous, cancellable inference.
5. A reproducible build and test run, with ARM64 CI.
6. Board adapters for thermal, power and throttle (Pi 4, Nano).
7. One runtime path instead of two.
8. Fault detection, isolation, recovery and diagnostic records.
9. GPU execution and telemetry for Jetson.
10. An installable, startable ARM64 package.

---

## L. Prioritized Development Roadmap

No rewrite is recommended. Keep the ABI, plugins, ONNX/Whisper/eSpeak engines, cgroup manager, contract parser, FSM and RLS predictor.

### Phase 1: Runtime core completion
- Fix cgroup release (for example, keep a dedicated supervisor leaf and move the daemon back to it).
- Make `ActionExecutor::stop` safe from its own thread; return non-zero on fatal errors; return to ARMED on activation failure.
- Prune completed requests. Make calibration interruptible.
- Add an end-to-end lifecycle test. Fix the build and commit or generate missing fixtures. Add CI.

*Exit:* 100 cycles with enforcement, no growth in threads or fds, stable RSS.

### Phase 2: ARM Linux hardware abstraction
- Decide minimum OS per board, including the Nano strategy.
- Common Linux layer plus Pi 4 and Nano adapters with explicit zone selection.
- Power providers that are real or absent; verify I²C devices before writing.

*Exit:* correct readings on both boards.

### Phase 3: Workload and backend integration
- Core-owned backend selection per model, using the existing registry.
- Fix CV output transfer. Converge daemon and `Runtime`.
- Decide LLM: implement llama.cpp or remove the mock.
- Jetson CUDA provider with CPU fallback.

### Phase 4: Telemetry and predictive management
- Memory, pressure and GPU telemetry with validity flags.
- Use the RLS predictor in the daemon; persist and reload calibration.

### Phase 5: Autonomous adaptation and QoS
- State-graph-driven actions; contract-driven thresholds and budgets.
- Enforce and report rate, latency and power targets.
- Measure that each action changes behaviour.

### Phase 6: Hardware health and self-diagnosis
- Start with range, staleness, noise and drift checks (EWMA, CUSUM) on each sensor.
- Then prediction residuals and cross-sensor consistency.
- Then classification with confidence, isolation, recovery and persistent local records.

### Phase 7: Physical validation on Pi 4 and Jetson Nano
- The test lists in sections D and E, plus 72-hour soak and fault injection.

### Phase 8: Cross-distribution ARM deployment and packaging
- Native `arm64` packages, one service unit, tested install/upgrade/remove.
- A second distribution per board family.

---

## M. Definition of Done

| Area | Measurable criterion |
|---|---|
| Build | Clean clone builds and passes all applicable tests on ARM64 in CI with documented commands; 0 failures; every skip explained |
| Lifecycle | 1,000 ARMED↔ACTIVE cycles under systemd with enforcement: 0 failures, stable fds and threads |
| Memory | 72 h active: RSS growth under an agreed bound (proposal: < 5%) after warm-up |
| Shutdown | SIGTERM in any state completes within 10 s |
| Recovery | Injected fatal error leads to restart or ARMED, with a diagnostic record |
| Adaptation | For every supported workload, each thermal state produces a measured change |
| Safety | Removing a sensor is detected within 2 s and leads to the documented safe action |
| Diagnosis | Each fault class has an injection test with measured detection rate and false-positive rate |
| Hardware | Section D and E test lists pass on physical boards, with logs kept |
| Packaging | Fresh install on each supported OS reaches ARMED, activates, deactivates and uninstalls cleanly |
| Documentation | Status claims link to reproducible evidence |

---

## Summary

1. **Maturity:** early prototype. Good parts, not yet a dependable runtime.
2. **Top 10 missing components:** section K.
3. **Top 10 implementation priorities:**
   1. Cgroup release and reactivation.
   2. Executor self-join and exit codes.
   3. Request-map leak.
   4. Build fix, fixtures, CI.
   5. Fail-safe telemetry; remove invented readings.
   6. Adaptation and action dispatch for plugin states.
   7. Interruptible, persisted calibration.
   8. Board thermal adapters (Nano `PMIC-Die` first).
   9. Plugin path and trust hardening.
   10. Startable default configuration and native ARM64 package.
4. **Raspberry Pi 4 readiness:** ~30% (estimate).
5. **Jetson Nano readiness:** ~10% (estimate).
6. **ARM distro portability:** low. Recent distributions only, and even those are unverified.
7. **First development task** [REC]: make the daemon lifecycle correct under resource enforcement. Fix findings 1–3 together and lock them down with one end-to-end test that runs ARMED→ACTIVE→ARMED→ACTIVE in a delegated cgroup, injects a fatal error, and asserts the cgroup, exit status and thread count. It needs no ARM hardware, and every later phase depends on it.
