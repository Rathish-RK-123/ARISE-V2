# ARISE-V2: canonical project status report

**This is the only authoritative status report.** Other status, phase and handoff reports were merged into it (see [Appendix B](#appendix-b-document-map-and-consolidation-record)). Update this file whenever implementation or testing changes the project's status. Do not add a competing status document.

Last updated: 21 Dec 2026 (x86 engineering session; the Raspberry Pi was disconnected).

**How to read the labels**

| Label | Meaning |
|---|---|
| **Implemented** | Code exists in the repository. Says nothing about whether it works. |
| **Tested (x86)** | Automated tests or scripted runs passed on the x86-64 development laptop. |
| **Partially validated** | Seen working on a Raspberry Pi 4, but not completely (for example with kernel limits off). |
| **Pending (Pi)** | Not run on a Raspberry Pi. Needs the board. |
| **Simulated** | A fault, load or sensor value injected by a test. Not a real event. |

**No result in this report from 21 Dec is a Raspberry Pi result.** The Pi results are those of 18 Dec, taken on commit `e9579fd`, which predates every change made on 21 Dec.

---

## 1. Project overview and architecture

ARISE (Adaptive Runtime for Inference Service Continuity at the Edge) is a C++20 daemon, `arised`, that runs an AI inference workload and lowers its intensity when the board is at risk. It targets the Raspberry Pi 4 (Linux, ARM64) first, and any modern Linux second.

### Control flow

```
sysfs / vcgencmd / hwmon ──► TelemetryEngine ──► PolicyEngine ──► Mission FSM ──► ActionExecutor ──► workload plugin
                                  │                  ▲                                  │
                                  ▼                  │                                  ▼
                           SafetyLayer          PredictiveManager              ResourceArbiter ──► cgroup v2
                       (hard trip, exit 100)    (forecasts, optional)           FaultManager ──► RecoveryManager
```

* **Lifecycle.** The daemon validates the contract and plugin, then waits **ARMED**, holding no model or device. `SIGUSR1` activates (**ACTIVE**); `SIGUSR2` releases. `SIGTERM` stops it cleanly. A failed recovery leaves the workload ARMED and `DEGRADED`; the daemon keeps running.
* **Contract.** A YAML QoS contract names the workload type, models, constraints, degradation steps, calibration, recovery, predictive and (new) isolation settings.
* **Workload plugins.** `dlopen`ed shared objects behind a C ABI (ABI v1, API v2, plus optional symbols for lifecycle, health probe, input provider, actions). Nine reference plugins plus the language-model plugin and a test-only fault-injection plugin.
* **Backends.** ONNX Runtime (default), whisper.cpp (optional), llama.cpp (the language-model plugin, optional), eSpeak (TTS).
* **Policy.** Temperature-driven state graph per plugin (`NOMINAL → …`), hysteresis and dwell, an RC thermal predictor (not calibrated for any board).
* **Resource enforcement.** `ResourceArbiter` + `CGroupManager` on cgroup v2: `cpu.max`, `cpu.weight`, `memory.max`, with kernel read-back. Needs systemd delegation (`Delegate=yes`, `DelegateSubgroup=main`) and the `cpu` and `memory` controllers.
* **Phase 5.** Fault detection with evidence and probable cause, bounded recovery, verified by successful inferences.
* **Phase 6.** Forecasting of CPU, memory, temperature and latency, with a "no change" baseline, scoring, and an optional adaptation (off by default).
* **Plugin isolation (new, 21 Dec).** Each plugin can run in its own worker process (`arise-plugin-host`), so a plugin crash or hang cannot kill the daemon. See [`docs/PLUGIN_ISOLATION.md`](docs/PLUGIN_ISOLATION.md).

### Repository layout

`include/arise/` public headers · `src/` daemon, WAL (plugin loader, isolation), arbiter, predictive, diagnostics, backends, plugins (`src/plugins/*`) · `tests/` GoogleTest suites and test plugins · `scripts/` lifecycle, predictive evaluation, Pi scripts (`scripts/pi/`) · `configs/` contracts · `systemd/` unit, slice, sysusers · `docs/` design and testing documents · `validation_logs/` raw logs (never committed).

### Build options that matter

`-DARISE_FETCH_GTEST=ON` (tests), `-DARISE_USE_WHISPERCPP=ON` (ASR; **cannot be combined** with the llama.cpp plugin, because the two `ggml` copies collide), `-DARISE_LLAMA_CPP_DIR=<llama.cpp v1.2.0 checkout with build/bin>` (language-model plugin).

---

## 2. Repository and commit state

| Item | State |
|---|---|
| Branch | `main` |
| Remote | `Rathish-RK-123/ARISE-V2`, `origin/main` = `cc64f2b` (checked 20 Dec by `git ls-remote`) |
| Local HEAD | the commit that adds this file (`git log -1`); code state is `a82f7e4` |
| Unpushed | ahead of `origin/main` by the commits listed below plus the 21 Dec ones (`git log origin/main..HEAD`) |
| Not committed on purpose | `validation_logs/` (raw logs) |

Already on GitHub (`origin/main`): `c8d457e` Phase 3 and 4 implementation · `858f5f4` Pi 4 runtime stability fixes · `08907e4` (titled "Describe your changes") · `cc64f2b` terminal banner and Pi verification scripts. **No Phase 5 or 6 work is on GitHub.** The unpushed commits below are also on the Pi (up to `59d10e1`).

Unpushed commits, oldest first:

| Commit | Content |
|---|---|
| `1fb35bd` | Phase 5 code: fault diagnosis and recovery |
| `6ee92cc` | Phase 5 docs |
| `66e2766` | Phase 6 code: predictive management, llama.cpp plugin |
| `345ca05` | Phase 6 docs |
| `e9579fd` | Host sensor probes no longer leak into redirected sysfs trees; lifecycle `ENFORCEMENT` override |
| `59d10e1` | Raspberry Pi 4 validation record (18 Dec) |
| `a82f7e4` | 21 Dec: plugin isolation, quota fix, external-CPU signal, trust list, packaging, tests |
| (next) | 21 Dec: this report, consolidation of old reports, benchmark script and docs |

**Nothing has been pushed.** An earlier push was rejected with GH007 (GitHub's private-email protection), and the local commits carry the same author address. The owner must either turn off "Block command line pushes that expose my email" in GitHub's email settings, or approve re-authoring the unpushed commits with the GitHub noreply address. Older and newer commits also use two spellings of the address (with and without a dot); check that the newer one is verified on the account or those commits will not count as contributions. No push, amend, rebase or history rewrite was done on 21 Dec.

---

## 3. Completed implementation phases

"Pi" is the state on a Raspberry Pi 4 as of 18 Dec.

| Phase | What | Implemented | Tested (x86) | Pi |
|---|---|---|---|---|
| 1 | Core: contract parser, FSM, safety layer, policy engine, telemetry, calibration, logging | Yes | Yes (unit) | Partially validated |
| 2 | Workload abstraction layer, backends, 9 reference plugins, `PluginManager` | Yes | Yes | Partially validated (time-series workload only) |
| 3 | Generic runtime, cgroup-v2 arbitration, `ActionExecutor`, input providers | Yes | Yes; kernel tests need delegation | **Pending**: kernel limits never validated on the Pi (memory controller disabled) |
| 4.1 | `arised` daemon, FHS install layout, `arise-status`, systemd unit | Yes | Staged install only | **Pending**: nothing installed on the Pi |
| 4.2 | Hardware discovery (CPU, memory, thermal, power, GPU, NPU, cgroup) | Yes | Yes | Partially validated |
| 4.3 | Observability: health states, structured events, `status.json` | Yes | Yes | Partially validated |
| 4.4 | Packaging (CPack deb/tar.gz, installer script) | Yes | Packages were built on x86 in August; not in the repository | **Pending** |
| Pi stability fixes | cgroup `EBUSY`, executor self-join, exit codes, memory growth per inference, default config (17 Dec) | Yes | Yes | Partially validated |
| 5 | Fault diagnosis and autonomous recovery | Yes | Yes | Partially validated (simulated faults, enforcement off) |
| 6 | Predictive resource and workload management; llama.cpp plugin | Yes | Yes | Partially validated; **forecasts show no skill; `adapt` was faulty on the Pi** |
| 6.1 (21 Dec) | Reliability and enforcement hardening: plugin isolation, quota fix, external-pressure signal, trust list, install fixes, fair scheduling | Yes | Yes (see §6) | **Pending: nothing from 21 Dec has touched a Pi** |

The Phase 1–4 documents under `docs/` (phase 3 and 4 acceptance, audits, certification) are kept as design and evidence records; their results are summarised in Appendix A.

---

## 4. Implemented components and capabilities

### 4.1 Plugin fault containment (new, 21 Dec) — Implemented, Tested (x86), Pending (Pi)

* `plugin_isolation: in_process | process` in the contract; `ARISE_PLUGIN_ISOLATION` overrides it. `process` is set in `configs/llm_workload.yaml`; the default stays `in_process`.
* `arise-plugin-host` loads the plugin; the daemon talks to it over two socketpairs (`src/wal/isolation_wire.hpp`, `src/wal/isolated_plugin.cpp`, `src/wal/plugin_host_main.cpp`). Every ABI symbol has a proxy, so nothing above `PluginWrapper` changed.
* A worker crash, kill or timeout returns a typed error (`kWorkerCrashed`, `kWorkerTimeout`, `kWorkerRestarted`). The existing recovery logic treats it as a backend failure; the next call starts a new worker and replays `initialize`, `configure`, `acquire`, `start`; the model must then be reloaded.
* Timeouts are real: inference uses `recovery.inference_timeout_ms`; model load 120 s; other calls 30 s. A hung call is killed, not waited for.
* Deactivation and shutdown give a running call `ARISE_RELEASE_GRACE_MS` (default 10 s) and then kill the worker, so a hung backend can no longer block shutdown.
* `release()` ends the worker: all plugin memory, threads and descriptors return to the kernel.
* ARMED keeps at most one idle worker (the selected plugin's, holding no model).

### 4.2 Resource enforcement — Implemented, Tested (x86 with real delegated cgroups), Pending (Pi)

* **CPU quota fix.** `ResourceArbiter` quotas were fixed fractions of **one core** (NOMINAL = 100000/100000 µs), capping the whole daemon to one core while ONNX Runtime and llama.cpp use four threads. Quotas are now percentages of the tenant's full quota (`full_cpu_quota_us`, set to `cores × 100000` by the daemon). NOMINAL is no longer a cap; Warm/Hot/Emergency throttle lower priorities first.
* **Separation of ARISE and the workload.** In process mode only the worker is placed in the workload cgroup; the daemon's control loop, safety layer and recovery stay in `main`, unthrottled by the workload's quota. Each restarted worker is attached to the cgroup before it is used (spawn hook); attach failure kills it. In process mode the CPU time and memory of the worker count as the workload's.
* In-process mode keeps the previous behaviour (the whole daemon is the tenant).
* Predictive status now reports `self_cpu_pct` (daemon + worker), `workload_cpu_pct` (worker) and `overhead_cpu_pct` (daemon).
* Service unit unchanged (no boot or service change was made). `ProtectHome=yes` stays: models belong in `/var/lib/arise/models`, and the language-model plugin and libraries are now installed under the prefix (§4.4).

### 4.3 Phase 6 predictive management — Implemented, Tested (x86), `adapt` default **off**

* Holt forecasts with a "no change" fallback and a scorer (MAE, TP/FP/TN/FN).
* **Fix (21 Dec).** The CPU signal is external load (system minus ARISE's own CPU) whenever ARISE's own use is known; its limit is `cpu_external_pct` (default 30, bounded 0–100). A risk needs the predicted external load **plus the workload's own demand** (from level-0 timings) to reach `cpu_high_pct`. Slowing down no longer makes the pressure look gone, and scoring continues while slowed.
* CPU scheduler `plan_rates`: critical first; higher priority still beats lower; **equal priorities now share max-min fairly in CPU terms** (before, the first of several equals took everything).

### 4.4 Plugin framework — Implemented, Tested (x86), Pending (Pi)

* **Integrity list.** Plugins are verified against a `sha256sum`-format list (`ARISE_PLUGIN_TRUST_FILE`, else `<plugin dir>/trusted.sha256`). A named list that cannot be read trusts nothing; an unlisted or modified plugin is not loaded; no list at all loads with a warning. `cmake --install` writes the list. **This is not a signature.** Whoever can write the plugin directory can also rewrite the list. Real signature verification (a public key held outside that directory) is **not implemented**.
* **Version checks** now run before `create()` in both loaders.
* **llama.cpp plugin tests** (`tests/llm_plugin_test.cpp`, run with `ARISE_LLM_TEST_MODEL=<gguf>`): manifest, text generation and model free, missing and corrupt model, repeated load/release memory, relocatable libraries; each in-process and isolated.
* **Packaging.** The llama.cpp plugin and its libraries install to `<prefix>/lib/arise/{plugins,llama}`; their run paths are rewritten so they do not point into a build tree. `arised` and the ONNX/ASR plugins get install-time run paths (`arised` previously failed to start from an installed tree because `libonnxruntime` was not found). A CTest (`InstalledLayout.IsSelfContained`) installs into a scratch prefix and checks every binary and plugin resolves its libraries and that the trust list matches.
* **Failure handling.** Worker start failure is a per-plugin load failure; a corrupt model fails the load, not the process.

### 4.5 Other existing capabilities (unchanged)

Phase 5 fault codes, recovery defaults (`failure_threshold 3`, `verify_successes 5`, `max_backend_restarts 2`, `max_workload_restarts 1`, `max_activation_retries 2`, backoff 1–30 s, `max_episodes 3`/600 s, `inference_timeout_ms 30000`); Phase 6 defaults (`enabled false`, `adapt false`, `sample_ms 1000`, `horizon_s 10`, `min_samples 10`, `consecutive 3`, `clear_s 30`, CPU 90 %, free memory 512 MB, temperature 75 °C, latency 1.5× early median, `min_rate_hz 0.05`); terminal banner; `arise-status`; hardware discovery; observability.

---

## 5. Outstanding bugs and engineering gaps

Status words: **Fixed (x86)** = fixed and regression-tested on x86, not yet seen on a Pi. **Open** = not fixed.

| # | Issue | Status |
|---|---|---|
| 1 | A plugin crash kills the daemon | **Fixed (x86)** with `process` isolation. Still true for `in_process` (the default). |
| 2 | A hung synchronous backend cannot be interrupted; shutdown waits for it | **Fixed (x86)** with `process` isolation. `in_process` unchanged. |
| 3 | ARMED memory grows over repeated activations (Pi: 44 → 101 MB over 40; x86 41 → 120 MB) | Isolation: **flat** (15 MB). In-process: **partly mitigated** by `malloc_trim` after release (41 → 64 MB over 40 on x86); allocator arenas are the likely cause, but the residual growth is not explained. |
| 4 | Daemon capped to one core in NOMINAL under enforcement | **Fixed (x86)** (`cpu.max` = whole machine verified under a real delegated cgroup). Effect on the Pi unverified. |
| 5 | Workload CPU read as external pressure; `adapt` slowed TinyLlama for its own load | **Fixed (x86)**, unit-tested. The Pi failure was not reproduced on the Pi after the fix. |
| 6 | llama.cpp plugin: no install rule, no automated test | **Fixed (x86)**. |
| 7 | Installed `arised` could not find its libraries (ONNX Runtime; whisper.cpp with ASR) | **Fixed (x86)**, regression-tested. Found on 21 Dec; affected all installed trees. |
| 8 | Plugin signature check was a stub | **Partly fixed**: SHA-256 integrity list. **Open**: real signatures. |
| 9 | Equal-priority workloads were not shared fairly by `plan_rates` | **Fixed (x86)**. Not wired to multiple workloads in one daemon (see 13). |
| 10 | Forecasts show no skill over "no change" | **Open.** x86 benchmark: **no skill, and `adapt` reduces throughput** (§7.2); `adapt` stays off. |
| 11 | Memory cgroup controller disabled on the Pi (`cgroup_disable=memory`) | **Open; needs owner approval.** `arised.service` cannot activate without it. |
| 12 | Cooling inadequate on the Pi (83.7 °C peak) | **Open** (hardware). |
| 13 | One daemon runs one workload. There is no multi-workload scheduler inside the daemon. Concurrency is several daemons, each with its own plugin worker | **Open by design.** |
| 14 | Thermal predictor not calibrated; health check falls back with warnings | **Open.** |
| 15 | Thermal state flaps with a 2 °C hysteresis band | **Open.** |
| 16 | `in_process` plugin search falls back to `./build` and `.` | **Open** (security note). |
| 17 | Older items in `RASPBERRY_PI_ISSUES.md` (camera plugin drops outputs, no watchdog, INA219 writes to `0x40`, logger truncates tracked `arise.log`, native `.deb` labelled `amd64`, …) | **Open**; see that file. |
| 18 | Memory-controller-independent CPU enforcement and memory-limit event monitoring (PSI) untested against real pressure | **Open.** |
| 19 | Whisper and llama.cpp plugins cannot share one build | **Open** (ggml collision). |

---

## 6. Test results

All "x86" results are from the development laptop: x86-64, 16 threads, Ubuntu 26.04, kernel 7.0, GCC 15.2, CMake 4.2, systemd 259. Real cgroup tests ran in a delegated user scope (`systemd-run --user --scope -p Delegate=yes`).

### 6.1 x86, 21 Dec

**Full suite** (`ctest` in `build/`, whisper.cpp ON, ONNX Runtime): **310 tests: 296 passed, 11 failed, 3 skipped**, 43 s (`ctest -j4`). All 11 failures are environmental (below). The new regression tests all pass (`IsolatedDaemon` and `InstalledLayout` included).

**Full suite, default build with the llama.cpp plugin** (no whisper, `ARISE_LLM_TEST_MODEL` = a 260K-parameter GGUF): **288 tests: 275 passed, 9 failed, 4 skipped**, 45 s (two of three full runs). In one run `RuntimePhase3Test.OneHundredRealActivationDeactivationCyclesAreResourceStable` also failed; it passed alone and in the other two full runs. That test measures RSS growth with a 64 kB bound and was not changed; the one-off is **unexplained**, probably parallel-load noise, and is listed as an open flake. The 9 stable failures are the same environmental ones (72, 111, 117, 118, 169–171, 182, 201); LLM plugin tests: 9/9 pass with the 260K model and with TinyLlama.

**Why tests fail** (all failures are environmental; none is a regression from this work):

| Tests | Cause |
|---|---|
| `ONNXEngineTest.LoadsRealModel…`, `PluginOutputBridgeTest.Transfers…`, `IntegrationRuntimeLoopTest.RefusesToFabricate…`, `…ZeroMockEndToEnd…` | model files are not in the repository (`tests/fixtures/*.onnx` is git-ignored) |
| `WhisperEngineTest.Test1…` and the whisper `RuntimePhase3` test | `ggml-tiny.bin` not present |
| `RuntimePhase3Test.OrchestratesRealESpeakTTS…` | TTS voice model not present |
| `CGroupManagerIntegration` ×2, `ResourceArbiterIntegration` | need a delegated cgroup; the same code passes in the delegated scope (§6.3) |
| `ProductionPackagingTest.VerifiedPackageArtifactsExist` | the `.deb` and `.tar.gz` release packages are not in the repository |

Skipped (3): the delegated-cgroup tests that skip without delegation.

**New regression tests added on 21 Dec** (none replaces or weakens an existing test):

| Suite | Tests | What they pin |
|---|---|---|
| `RecoveryDaemon` (existing; one changed, see below) + `IsolatedDaemon` | +6 | plugin `abort()` does not kill the daemon and recovers; hard hang cancelled by timeout; shutdown during a hard hang does not wait; deactivation during a hang releases the worker; 6 activate/release cycles leave no worker; 3 repeated crashes stay contained |
| `MultiWorkload` | 5 | 3 concurrent daemons make comparable progress; a neighbour's crash leaves another untouched while the victim recovers; an externally killed worker recovers independently; a hung workload is cancelled while the other keeps pace; releasing one does not stop the other |
| `PluginManagerTest` | +6 | SHA-256 vectors, list parsing, trust list accepts only matching files, rejects a tampered plugin, unreadable named list fails closed; isolated plugin lifecycle; killed worker does not take the manager down and restarts |
| `ResourceArbiterPolicyTest` | 2 | quota scales with the tenant's full quota (1, 4, 8 cores); low priority throttled first |
| `Scheduler` | 3 | equal priorities share fairly regardless of order; small demands satisfied and surplus shared; higher priority still wins, minimums hold |
| `PredictiveManager` / `SystemSampler` | 3 | own CPU is not external pressure; external pressure still triggers; daemon, workload and rest-of-system CPU are separated |
| `LlmPlugin` (8, in-process and isolated) + `LlmPluginBuild` | 9 | see §4.4 (skip without a model) |
| `InstalledLayout` | 1 | installed tree is self-contained |

One existing test was changed, with its reason: `RecoveryDaemon.PredictionSlowsTheWorkloadWithoutDisturbingRecovery` relied on any system CPU use being "pressure". Under the corrected rule it needs load that is not the workload's, so it now starts a busy-loop process (simulated external load) and sets `cpu_external_pct: 1`. It is stricter, not weaker: before, it could pass for the wrong reason. Found when it failed once under TSan load.

### 6.2 x86 sanitizers, 21 Dec

| Sanitizer | Targets | Result |
|---|---|---|
| ASan + UBSan (+ LeakSanitizer) | `arise_plugin_manager_test` (17), `arise_predictive_test`, `arise_arbiter_test`, `arise_recovery_daemon_test` (15), `arise_multi_workload_test` (5) | All pass except the 3 delegation-dependent arbiter tests. **0 sanitizer reports.** The instrumented daemon and worker, run through 3 activate/release cycles and SIGTERM in both modes, printed no ASan, LSan or UBSan errors. |
| TSan | same, minus arbiter | **0 ThreadSanitizer warnings** in the test processes. One daemon test timed out once (see §6.1); it passed on rerun. |

Limits: the tests' daemon stderr is discarded unless a test fails, so the direct ASan daemon runs above are the evidence for the daemon itself. Sanitizers were not run over the whole suite.

### 6.3 x86 lifecycle, enforcement **required**, delegated cgroup, 21 Dec

`scripts/lifecycle_check.sh` with `ARISE_PLUGIN_ISOLATION=process`, 5 cycles, time-series ONNX workload: **all checks passed** (16), including the new ones: the worker is in the workload cgroup and the daemon is not; NOMINAL `cpu.max` = 1 600 000 (16 cores); a restarted worker is placed in the cgroup too; no cgroup error lines; SIGTERM exits 0 in ACTIVE, calibrating and degraded states; transient systemd unit restarts the daemon.

Installed-tree smoke test (scratch prefix, `cmake --install`): the installed `arised` with the isolated llama.cpp plugin and the 260K model ran 101 inferences and exited 0; a plugin with one byte appended was rejected (`Integrity check failed, not loading`).

### 6.4 x86, earlier

| Date | Run | Result |
|---|---|---|
| 17 Dec | Baseline, whisper ON | 227 tests: 212 passed, 12 failed, 3 skipped |
| 17 Dec | After stability fixes, default / whisper / delegated subset | 206: 191/10/5 · 237: 221/12/4 · 18: 17/0/1 |
| 18–19 Dec | Final before 21 Dec work (phases 5 + 6) | 283 tests: 269 passed, 11 failed, 3 skipped |
| 17 Dec | ThreadSanitizer on `arise_stability_test` | 9 passed, 1 skipped, 0 warnings |

### 6.5 Raspberry Pi 4, 18 Dec (commit `e9579fd`; **before** all 21 Dec changes)

Method: commits copied by `git bundle` over SSH, built natively, then `scripts/pi/verify.sh` (tests, delegated cgroup tests, lifecycle, thermal experiment), then extra lifecycle, TinyLlama and forecasting runs. All faults and CPU load were **simulated**. Raw logs are in `validation_logs/` (not committed).

Platform: Pi 4 Model B Rev 1.5, 8 GB, Debian 13 aarch64, kernel 6.18, GCC 14.2, CMake 3.31.6 (portable), systemd 257. cgroup controllers `cpuset cpu io pids` (**no memory**). Native ARM64 build passed with no source changes (44 min, `-j2`).

| Run | Passed | Failed | Skipped |
|---|---|---|---|
| Unit suite, final code (252) | **233** | **13** | 6 |
| Unit suite, before the `e9579fd` fix (252) | 230 | 16 | 6 |
| Delegated cgroup subset (19) | 14 | 3 | 2 |
| Lifecycle, enforcement required | 11 checks | 3 checks | – |
| Lifecycle, enforcement off | 13 checks | 0 | – |
| Thermal experiment | 5 checks | 0 | – |

Why the 13 unit tests failed: 4 (72, 104, 110, 111) model files not in the clone; 6 (113, 114, 116–118, 173) TTS voice model; 2 (161, 162) memory controller disabled; 1 (192) x86 packages not built. Causes for 104 and the TTS tests were inferred from failed model loads. Three earlier failures (88, 169, 182) were real and were fixed in `e9579fd`. Enforced-lifecycle failures: activation is refused without the memory controller, which is correct.

Per-suite Pi results, final code (passed/failed/skipped):

* **All passing:** Version 1, PhaseOne 1, FSM 30, Safety 11, ContractParser 12, WorkloadLifecycle 1, Calibration 5, ConfigResolution 3, InferenceManager 3, LlamaEngine 4, PolicyEngine 8, Telemetry 5, SensorDiscovery 4, WAL 3, PluginManager 7, PluginInputContract 1, NonCVValidation 4, SyntheticPluginFSM 1, NLP (engine 2, lifecycle 2, plugin 3), TimeSeries (engine 3, plugin 3, input 1), Anomaly (3, 3), RLPolicy (3, 3), Robotics 5, SensorFusion 6, CGroupManager 4, BackendRegistry 1, HardwareInventory 1, ThermalPredictor 1, ProductionFoundation 5, HardwareDiscovery 8, Observability 5, Banner 6.
* **Phase 5, all passing:** FaultModel 1, FaultManager 3, PressureMonitor 1, RecoveryPolicy 1, RecoveryManager 6, ExecutorRecovery 4, RecoveryDaemon 9.
* **Phase 6, all passing (14):** Forecaster 1, ForecastScorer 2, SystemSampler 1, Scheduler 1, ProactivePolicy 1, PredictiveManager 8.
* **With failures or skips:** ONNXEngine 0/1/0, PluginOutputBridge 0/1/0, IntegrationRuntimeLoop 0/2/1, TTSEngine 0/2/0, TTSPlugin 1/3/0, RuntimePhase3 6/1/1, CGroupManagerIntegration 0/1/1, ResourceArbiterIntegration 0/1/0, ProductionPackaging 4/1/0, StabilityRegression 10/0/1, CvPluginInputContract 0/0/1, CvPluginLifecycle 1/0/1.

`LlamaEngineTest` covered the older engine, not the llama.cpp plugin (which now has its own tests, §4.4).

---

## 7. Performance and resource measurements

### 7.1 x86, 21 Dec (not transferable to the Pi)

**Memory across activation cycles** (time-series ONNX workload, ARMED RSS after each release):

| Mode | Cycle 1 | 5 | 12 | 20 | 40 |
|---|---|---|---|---|---|
| In-process, before | 41.7 MB | 70 | 98 | 110 | 120 |
| In-process, `malloc_trim` after release (kept) | 38.7 | 46.6 | 48.7 | 49.6 | 63.8 |
| In-process, `MALLOC_ARENA_MAX=1` (not adopted) | 41.3 | 48.9 | 50.6 | 43.6 | 52.1 (cycle 30) |
| **Isolated (`process`)** | **15.1** | **15.1** | **15.2** | **15.2** | **15.2** |

While ACTIVE the isolated worker holds about 40 MB (the model) and the daemon about 15 MB; both returned to the kernel on release. Threads: 2 ARMED, 6 ACTIVE, flat. File descriptors flat (4).

`malloc_trim` is kept because it is measurably better, but the residual growth in-process is unexplained, so isolation is the recommended mode for long-lived workloads. `MALLOC_ARENA_MAX` was tried and not adopted (it changes global behaviour and did not reach flat).

**60 s soak, isolated:** 300 inferences, daemon+worker RSS growth 2.5 MB (< 4 MB bound), daemon CPU 0.9 %.

**Isolation cost** (fault plugin, one-element tensor, 101 inferences each, measured while other builds were running, so noisy): median 0.026 ms in-process vs 0.183 ms isolated, p95 0.040 vs 0.294 ms. About 0.16 ms per call; negligible against inference times of milliseconds to seconds. Tensors are copied through a socket, so large inputs would cost more (not measured).

### 7.2 Phase 6 forecasting benchmark, x86, 21 Dec

Real TinyLlama 1.1B Q4_K_M (`tinyllama.gguf`, 668 MB) through the full daemon with `plugin_isolation: process`, on a quiet x86 laptop with 16 threads. `scripts/predictive_benchmark.sh` ran each load shape for 270 s (mixed: 330 s) in three modes: `disabled` (the no-change baseline), `observe` (forecasts scored, no action) and `adapt`. CPU load is **simulated** with `yes` processes. One run per cell, so small differences are noise. Raw summaries are in `validation_logs/x86-predictive-bench/` (not committed). **x86 only: the 16-thread laptop is not a Pi.**

Throughput, latency and reaction (a slowdown during load is a correct reaction, one without load is a false positive):

| load | mode | inferences | latency mean / p95 ms | daemon CPU % | slowdowns (load / no load) | s to first slowdown |
|---|---|---|---|---|---|---|
| steady | disabled | 407 | 659.1 / 683.4 | 0.6 | 0 / 0 | none |
| steady | observe | 408 | 657.2 / 691.5 | 0.7 | 0 / 0 | none |
| steady | adapt | 319 | 730.6 / 961.5 | 0.7 | 0 / 3 | none |
| pulses | disabled | 272 | 987.1 / 2858.5 | 0.4 | 0 / 0 | none |
| pulses | observe | 266 | 1005.8 / 3235.8 | 0.5 | 0 / 0 | none |
| pulses | adapt | 116 | 1547.3 / 4279.1 | 0.5 | 1 / 1 | [4.1, none, none, none] |
| ramp | disabled | 324 | 829.5 / 1585.2 | 0.5 | 0 / 0 | none |
| ramp | observe | 329 | 818.8 / 1421.5 | 0.6 | 0 / 0 | none |
| ramp | adapt | 150 | 910.9 / 1577.9 | 0.4 | 4 / 1 | [16.6, 20.9, 19.4] |
| mixed | disabled | 411 | 797.7 / 1494.6 | 0.5 | 0 / 0 | none |
| mixed | observe | 404 | 811.0 / 1540.3 | 0.6 | 0 / 0 | none |
| mixed | adapt | 162 | 1034.1 / 2461.9 | 0.5 | 5 / 1 | [12.8, 22.0, 7.7, none] |

Forecast quality (`observe` runs; the forecast is a 10 s horizon, "no change" repeats the last value; TP/FP/TN/FN count risk calls over the run):

| load | metric | MAE forecast | MAE no change | TP | FP | TN | FN |
|---|---|---|---|---|---|---|---|
| steady | cpu_pct | 4.543 | 4.398 | 0 | 0 | 246 | 0 |
| steady | mem_available_mb | 26.5 | 24.08 | 0 | 0 | 247 | 0 |
| steady | temp_c | 1.202 | 0.9838 | 0 | 11 | 233 | 3 |
| steady | latency_ms | 21.42 | 14.39 | 0 | 0 | 247 | 0 |
| pulses | cpu_pct | 26.64 | 26.41 | 84 | 40 | 81 | 40 |
| pulses | mem_available_mb | 21.47 | 20.44 | 0 | 0 | 246 | 0 |
| pulses | temp_c | 0.7635 | 0.5163 | 0 | 11 | 235 | 0 |
| pulses | latency_ms | 1605 | 1427 | 54 | 50 | 74 | 67 |
| ramp | cpu_pct | 18.37 | 16.02 | 138 | 20 | 61 | 28 |
| ramp | mem_available_mb | 17.81 | 17.1 | 0 | 0 | 248 | 0 |
| ramp | temp_c | 1.176 | 0.9274 | 4 | 32 | 180 | 32 |
| ramp | latency_ms | 595.5 | 405.2 | 3 | 40 | 166 | 38 |
| mixed | cpu_pct | 19.55 | 18.12 | 121 | 32 | 116 | 37 |
| mixed | mem_available_mb | 21.16 | 19.61 | 0 | 0 | 307 | 0 |
| mixed | temp_c | 1.084 | 0.9414 | 49 | 45 | 180 | 33 |
| mixed | latency_ms | 598.4 | 487.9 | 12 | 35 | 207 | 52 |

What this shows:

* **No forecasting skill.** On every metric the forecast's error was equal to or **worse** than "no change" (for example ramp latency 595 vs 405 ms, mixed temperature 1.08 vs 0.94 °C). Memory never moved, so nothing could be tested.
* **False positives and negatives are high** for CPU and latency risks: pulses CPU 40 FP / 40 FN against 84 TP; ramp latency 40 FP / 38 FN against 3 TP; steady temperature 11 FP with no real risk.
* **`adapt` has no measurable benefit and a clear cost.** Inferences completed fell from 272 to 116 (pulses), 324 to 150 (ramp), 411 to 162 (mixed) and 407 to 319 (steady, with 3 slowdowns and no load at all). Mean latency did not improve. The first reaction came 4 to 22 s after load began, and slowing down does nothing about load that comes from other processes.
* **Overhead is negligible:** the daemon used 0.4 to 0.7 % of one core in every mode; `observe` matched `disabled` in throughput and latency.
* **The own-CPU defect is gone on x86:** with TinyLlama using about 400 % CPU the steady run in `observe` mode raised no CPU risk (0 TP, 0 FP). The `adapt` steady run still slowed 3 times with no load; the log shows why: three times `proactive_slowdown reason=forecast_pressure temp_c=71 predicted=75.9–76.6 limit=75 confidence=low`, and the real temperature then fell to 63–65 °C (`pressure_not_observed`). So a low-confidence temperature forecast triggered the slowdown, not CPU. No change was made for this; it is an open finding (act only on forecasts above a confidence level).

**Decision: `adapt` stays off. Forecasting stays in observe-only use.** No forecasting change was made, because no measurement supported one.

### 7.3 Raspberry Pi 4, 18 Dec (enforcement off unless stated)

| Measure | Result |
|---|---|
| ARMED before first use | 17 MB, 2 threads, 0 % CPU |
| 600 s soak (time-series ONNX) | 2999 inferences, +128 kB, 131.5 % CPU of 400 %, 65 °C |
| 40 cycles, ARMED memory | 44 → 87 (cycle 8) → 94 (12) → 101 MB (25–40) |
| Thermal experiment (throttle 57 °C, recover 55 °C, idle 48.7 °C) | no adaptation (600 s): avg/peak 61.2/66.2 °C, 135 % CPU, 5 Hz · adaptation (900 s): 55.4/58.4 °C, 50 % CPU, 1 Hz while reduced; adaptation latency 1.025 s; state flapped with the 2 °C band; power not measured |
| TinyLlama Q4_K_M alone | 5.2–5.8 tok/s generation, 12.0–12.9 prompt; load 15.2 s cold, 0.35 s cached; 673 MB peak RSS |
| TinyLlama under ARISE | 4.8–6.6 s per 16-token inference; first inference 16.6–19.5 s after activation; 695–698 MB ACTIVE, 28–42 MB released, 16 MB before first use; 10 threads ACTIVE, 2 ARMED; 3 cycles, exit 0 |
| Thermal behaviour with TinyLlama | above 78 °C: `NOMINAL → REDUCE_TOKENS`, one inference per 20 s, cooled to about 67 °C; llama.cpp alone reached 83.7 °C and firmware throttling (`0x80008`) |
| Forecast MAE, ARISE / no change (observe mode, single runs) | steady 180 s: CPU 58.5/58.1, temp 3.94/3.89, latency 1139/805 ms · pulses 270 s: 39.2/36.6, 2.55/2.50, 4081/2696 · ramp 270 s: 44.0/44.5, 2.18/2.11, 4400/3124 |
| `adapt` mode, pulses | two false slowdowns in the first seconds, never relaxed (read TinyLlama's own load as pressure) |
| Forecasting overhead | 0.26 ms CPU per 1 s step (~0.03 % of one core) |
| Power | under-voltage resolved; no power-draw sensor |

**Validation parameters** (`scripts/lifecycle_check.sh`; time-series ONNX, `ENFORCEMENT=off`, `SOAK=600`, `CYCLES=5` and `40`): reaches ARMED; holds no device or model while ARMED; survives cycles; no cgroup errors; ACTIVE threads released; soak growth < 4 MB; SIGTERM exits 0 within 10 s when ACTIVE, calibrating or degraded; lost input ends ARMED; fatal error exits non-zero; no self-join deadlock; a transient systemd unit restarts it.

---

## 8. Known limitations and risks

* **Everything from 21 Dec is x86 only.** Process isolation, the quota fix, the external-pressure signal and the install fixes have not run on ARM or on a Cortex-A72. Do not claim them for the Pi.
* **`in_process` is still the default**, so the default configuration keeps the crash, hang and memory-growth problems. Isolation is opt-in per contract.
* Isolation needs `fork`/`posix_spawn` and a second process per plugin. On a 4 GB Pi the worker's memory is the model's; the daemon adds about 15 MB.
* The SHA-256 list detects accidental change and tampering by someone who cannot also edit the list. It is not a signature. Plugin discovery still falls back to `./build` and `.`.
* A killed worker loses its model: the next inference after a crash returns "restarted; reload", and recovery reloads it. Loading TinyLlama took 15 s cold on the Pi, so a crash costs that long.
* A hung call is killed only at its deadline. `recovery.inference_timeout_ms` must exceed the slowest legitimate inference (120 s for TinyLlama on the Pi).
* Cgroup enforcement (and therefore `arised.service`) needs the memory controller; with it missing the daemon refuses to activate.
* The Pi's cooling is inadequate for sustained LLM inference; all Pi latency figures are affected by firmware throttling.
* Forecasting: no skill over "no change" on any load tested, and `adapt` must stay off unless the benchmark in §7.2 shows a benefit.
* One daemon = one workload; there is no cross-workload arbiter in a single process, so multi-workload fairness at the CPU-quota level depends on the kernel (`cpu.weight` by priority) rather than on `plan_rates`.
* The multi-workload tests use the fault-injection plugin, not several heavy models; they show containment and independent recovery, not performance under shared CPU.
* Hardware-dependent items never exercised: INA219/INA3221 power sensors, camera and I²C workloads, GPU/NPU, Jetson, RK3588.

---

## 9. Next development priorities

1. **Owner:** resolve the GH007 push block; push (only the owner does this).
2. **Pi:** run the checklist in §10 with `plugin_isolation: process`, **enforcement off first**, then on.
3. **Pi, with approval:** back up `/boot/firmware/cmdline.txt`, add `cgroup_enable=memory` to its single line, reboot; then rerun `verify.sh` and the lifecycle check with enforcement on.
4. Add cooling, then repeat TinyLlama latency and thermal runs.
5. Decide whether to make `process` the default for plugins that load large models.
6. Install and test the systemd service on the Pi (with approval, `sudo`): confirm that `ProtectHome=yes` is not a problem now that plugin, libraries and models are under `/usr/lib/arise` and `/var/lib/arise`.
7. Real plugin signatures (key outside the plugin directory).
8. Calibrate the thermal predictor on the Pi; widen the thermal hysteresis band.
9. A real in-process multi-workload scheduler, if the product needs it, using `plan_rates` and per-worker cgroups.
10. Investigate the residual in-process memory growth (a heap profile over 100+ cycles).

---

## 10. Raspberry Pi deployment and validation checklist

Pi: `pi@10.42.0.206`, repo `/home/pi/ARISE-V2`, llama.cpp and TinyLlama in `/home/pi/edge-ai-baseline`. It was unreachable on 20–21 Dec; the SSH session must be reopened. Never put the password in a command or file.

**Before anything**

- [ ] Connect (close the session afterwards with `ssh -S ~/.ssh/arise-pi.sock -O exit pi@10.42.0.206`), record `cat /proc/device-tree/model`, `uname -srm`, `vcgencmd get_throttled` (want `0x0`), `cat /sys/fs/cgroup/cgroup.controllers`.
- [ ] Copy the commits (`scripts/pi/deploy.sh`, `git bundle`); do not push to GitHub from here.
- [ ] CMake ≥ 3.28 (Trixie, or the portable CMake 3.31.6 in `edge-ai-baseline/tools`).

**Build and tests** (needs a network for dependencies)

- [ ] Configure and build natively, `-j2` (≈44 min): `cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DARISE_FETCH_GTEST=ON -DARISE_LLAMA_CPP_DIR=$HOME/edge-ai-baseline/llama.cpp`
- [ ] Full `ctest`; expected failures are the environmental ones in §6.5; **any new failure is a regression**.
- [ ] New suites on ARM: `IsolatedDaemon.*`, `MultiWorkload.*`, `InstalledLayout.*`, `PluginManagerTest.*`, `Scheduler.*`, `PredictiveManager.*`, `LlmPlugin.*` with `ARISE_LLM_TEST_MODEL` set to TinyLlama.
- [ ] `scripts/pi/verify.sh`.

**Isolation and recovery (enforcement off)**

- [ ] `ARISE_PLUGIN_ISOLATION=process ENFORCEMENT=off CYCLES=40 SOAK=600 scripts/lifecycle_check.sh build validation_logs/pi/<run>`; compare ARMED memory with 44 → 101 MB in-process.
- [ ] Same with `in_process` for a same-day baseline.
- [ ] TinyLlama through ARISE in `process` mode: tokens/s, first-inference time, RSS of daemon and worker, 3+ cycles, then a longer soak (≥ 30 min) with cooling.
- [ ] Kill the worker during an inference (`kill -9`); confirm recovery and the model reload time.
- [ ] Set a short `inference_timeout_ms` and hang it (`hard_hang` mode of the test plugin); confirm cancellation.

**Enforcement (needs the memory controller; owner approval for the boot change)**

- [ ] `cgroup.controllers` shows `memory`.
- [ ] `scripts/lifecycle_check.sh` with `ENFORCEMENT=required`, `process` mode: worker in `arise-workloads`, daemon in `main`, NOMINAL `cpu.max` = 4 × 100000, no cgroup errors.
- [ ] Delegated cgroup unit tests (`ctest -R 'CGroup|ResourceArbiter|Stability'` in a delegated scope): expect 0 failures.
- [ ] TinyLlama latency with enforcement on vs off; confirm the one-core cap is gone.

**Prediction**

- [ ] `scripts/predictive_eval.sh` (see §7.2) on the Pi for steady, pulses, ramp, mixed in `disabled`, `observe` and `adapt` modes; keep `adapt` off unless there is a measured benefit.

**Service (needs `sudo`; ask first)**

- [ ] Install to `/usr`, `/etc`, `/var` (`-DCMAKE_INSTALL_PREFIX=/usr -DCMAKE_INSTALL_SYSCONFDIR=/etc -DCMAKE_INSTALL_LOCALSTATEDIR=/var`); `trusted.sha256` present; the service starts `arised` with the llama.cpp plugin from `/usr/lib/arise`, models in `/var/lib/arise/models`.

**Do not**: push to GitHub; amend or rebase; weaken or delete tests; overwrite `validation_logs/`; claim Pi results from x86 runs; edit `/boot/firmware/cmdline.txt` or services without approval.

---

## 11. Status matrix: implemented, tested, partially validated, pending

| Capability | Implemented | Tested (x86) | Partially validated (Pi, 18 Dec) | Pending (Pi) |
|---|---|---|---|---|
| Core daemon, lifecycle, FSM, safety | ✔ | ✔ | ✔ | long soak, cooled board |
| Plugin loading (in-process) | ✔ | ✔ | ✔ | – |
| **Plugin process isolation** | ✔ | ✔ (daemon + ASan/TSan + multi-workload) | – | **all** |
| Plugin integrity list (SHA-256) | ✔ | ✔ | – | installed service |
| Plugin signatures | – | – | – | **not implemented** |
| llama.cpp plugin | ✔ | ✔ (tiny model) | ✔ (TinyLlama, enforcement off) | with isolation; with enforcement |
| llama.cpp plugin install/packaging | ✔ | ✔ (scratch prefix) | – | real install |
| cgroup-v2 enforcement | ✔ | ✔ (delegated scope) | ✗ (memory controller off) | **all** |
| CPU quota scaling (NOMINAL uncapped) | ✔ | ✔ | – | **verify** |
| Worker-only cgroup tenancy | ✔ | ✔ (lifecycle, delegated) | – | **verify** |
| Phase 5 fault detection and recovery | ✔ | ✔ | ✔ (simulated faults) | real faults |
| Worker crash/hang containment | ✔ | ✔ | – | **all** |
| Phase 6 forecasting | ✔ | ✔ | ✔ (no skill) | re-benchmark |
| External-pressure CPU signal | ✔ | ✔ (unit, benchmark) | – | **verify** (the Pi `adapt` failure) |
| Predictive `adapt` | ✔ (off) | ✔ | ✗ (faulty on the Pi) | only if §7.2 and the Pi both show benefit |
| Fair equal-priority scheduler | ✔ | ✔ (unit) | – | not wired to a multi-workload daemon |
| Multi-workload (several daemons) | ✔ | ✔ (fault plugin) | – | with real models |
| Installed-tree self-containment | ✔ | ✔ | – | real install |
| systemd service | ✔ (unchanged) | staged install | ✗ | **all** |
| Power telemetry (INA219/INA3221) | ✔ | mock only | ✗ no sensor | needs a sensor |
| Jetson, RK3588, GPU/NPU | partial | mock | – | needs hardware |

---

## Appendix A: historical evidence (merged from earlier reports)

Kept so that the test history is not lost. Older figures describe older code.

**5 Aug 2026 (`ARISE_Status_Report.md`, a status plus full source dump, since removed).** 61/61 tests passed. Local build lacked OpenCV/ONNX, so the C++ logic was verified without a full integration build. Working end to end then: contract parsing, policy engine (FPS to 10 % in EMERGENCY), lock-free model switching, safety layer (exit 100 and `/run/arise.shutdown` above 85 °C), calibration. Decisions: `std::jthread` with `stop_token` replaced `detach()`; a composite sensor provider falls back to sysfs if the INA219 is absent; the thermal exit is a deliberate fail-fast before destructors. Open question then: monolithic daemon vs publish/subscribe for universal workloads. Stub-only headers: `configuration`, `error`, `event_bus`, `logger`, `phase1`, `types`, `utility`, `version`.

**11 Aug 2026 (`ARISE_PROJECT_HANDOFF_REPORT.md`, since removed; head `de71017`).** 113/113 tests passed, almost all on mocks (`MockBackendEngine`, `MockSensorProvider`, `get_mock_cv_graph`). Self-assessment: architecture 100 %, core logic 90 %, hardware integration 10 %, real inference 10 %. Discrepancies then: `whisper_engine.cpp` was not linked; the arbiter and `CGroupManager` were skeletons; the daemon crashed without `/etc/arise/arise.yaml`. Warnings to the next engineer: do not assume Pi validation exists; do not rebuild verified FSM/policy math; the WAL pattern is good. (All three discrepancies have since been resolved.)

**20 Aug 2026 (`PROJECT_STATUS.md` v4.4.1, since removed; head `9c10ebb`).** Phases 1–4 reported software-complete: 216 registered tests, 211 passed, 5 skipped (delegated cgroup tests), 0 failed; ARM64 cross-compiled with `aarch64-none-linux-gnu-gcc` (binaries verified with `readelf`); CPack `.deb` and `.tar.gz` for x86_64 and aarch64 (245 MB each); RPM blocked (`rpmbuild` missing); ASan clean with a 14-byte vendor-only ONNX Runtime leak; "Frozen Core" files (`fsm`, `safety`, `policy_engine`, `telemetry`, `contract`, `workload_plugin.hpp`) unmodified through Phase 4. Self-assessed overall completion about 95 %, Pi 0 %. Phase 4 test counts: 4.1 production foundation 5 tests (134/134 at the time), 4.2 hardware discovery 8, 4.3 observability 5 (213/213), 4.4 packaging 3. Phase 3: 188 tests; real PatchTST, Whisper (`ggml-base` → `ggml-tiny` adaptation) and eSpeak runs end to end; 4 cgroup tests skipped without delegation. ROS 2/DDS deferred by decision (`docs/phase3_scope_resolution.md`). Runtime model: Appendix C `arise::Runtime` facade with zero workload-type branches, 25 ms asynchronous control ticks, RLS RC thermal predictor `T(k+1) = a·T(k) + b·P(k) + c` with a +5 °C fallback below 4 observations.

**Phase 4 certification matrices (`phase4_final_certification.md`, `phase4_pre_4_4_final_certification.md`, since removed).** Pre-4.4: 213 tests, 208 passed, 5 skipped; real kernel cgroup enforcement verified under a transient systemd unit with recorded `cpu.stat` throttling; isolated-prefix install clean of developer paths. Final: 216 tests, 211 passed, 5 skipped, 66 s; `.deb`/`.tar.gz` verified with `dpkg-deb` and `tar`; clean-machine run of the installed daemon; installer modes `install|upgrade|uninstall|status`; RPM environmentally blocked; Pi runtime **pending hardware**. (The "installed daemon" results of that period were obtained where the build tree existed; the library-path defects fixed on 21 Dec show that an installed tree on a clean machine was not actually self-contained.)

**17 Dec 2026 x86 baseline and stability work (`RASPBERRY_PI_TODAY_PLAN.md`, `RASPBERRY_PI_VALIDATION.md`, since removed; base `c8d457e`).** Ten priority items fixed, each with a regression test or script: (1) cgroup `EBUSY` and failed reactivation (daemon had been moved back into the delegated root, which cgroup v2 forbids; now returns to the origin leaf); (2) executor self-join (callback called `stop()` on the executor thread); (3) fatal errors exited 0 (now 1; thermal stays 100); (4) SIGTERM ignored during calibration (calibration cancellable; the 300 s no-load thermal test removed); (5) memory growth per inference (finished requests were never removed; last 16 kept); (6) state changed but rate did not (degraded states run at `min(min_rate, 2.5 Hz)`); (7) action names mismatched (`switch_model` vs `model_switch`; state name now delivered to the plugin); (8) Jetson picked `PMIC-Die` (skipped, fake-sysfs test only); (9) invented readings of 5 W, 45 °C and 0 for "missing" removed (status reports `null`); (10) default build and config failed (plain `cmake` builds; default workload is time-series; CV moved to `configs/arise.cv.yaml`). Also: a shutdown hang in `ONNXEngine`/`LlamaEngine` (lost wake-up; 1 hang in 60 runs → 0 in 200) and shared-file test races (now `RESOURCE_LOCK`). Decisions to check: default workload changed to time-series; degraded rate ceiling 2.5 Hz is a chosen value; `WorkloadPlugin::execute_action` added to the C++ host interface (plugin C ABI unchanged).

Lifecycle script before/after (x86, `c8d457e`): repeated activate/release **failed at cycle 2** before, passed after; no cgroup errors (was failing); SIGTERM during calibration **segfaulted**, now exit 0; fatal error exit status 0 → 1; executor self-join deadlock → none; systemd restart after failure no → yes. x86 measurements then (time-series ONNX, enforcement on): ARMED 13.8 MB / 0.0–0.2 % CPU / 2 threads; ACTIVE first cycle 48 MB; ARMED after release 41 → 69 MB over 5 cycles, level near 93 MB over 25; ACTIVE CPU at 5 Hz 65–124 % of a core (unexplained variance); 60 s soak growth 0.25–1.2 MB; activation to first inference 0.17–0.20 s; release 0.03–0.18 s; latency median 4.0 ms, p95 4.9 ms; diagnostic check about 4 ns per sample. Reference books used for the cgroup/self-join reasoning: Kerrisk, *The Linux Programming Interface*; Williams, *C++ Concurrency in Action* 2nd ed.; White, *Making Embedded Systems* 2nd ed. (none covers cgroups; that fix rests on reproduced kernel behaviour).

**18 Dec 2026 Pi results** are in §6.5 and §7.3 in full (from `docs/PHASE5_PHASE6_RASPBERRY_PI4_REPORT.md`, since removed).

**ARM-first audit (`ARISE_ARM_FIRST_AUDIT.md`, kept).** Pre-17-Dec code audit: Pi 4 readiness estimated about 30 %, Jetson Nano about 10 %, with an implementation matrix, portability notes and a ranked roadmap. It describes the code before the 17 Dec fixes.

---

## Appendix B: document map and consolidation record

**Authoritative:** this file.

**Kept, with their role**

| File | Role |
|---|---|
| `README.md`, `ARCHITECTURE.md`, `agents.md`, `CONTRIBUTING.md` | entry points; now point here |
| `RASPBERRY_PI_ISSUES.md` | issue record (updated 21 Dec) |
| `ARISE_ARM_FIRST_AUDIT.md`, `audit_results.md` (+ `audit.py`) | audits and raw evidence |
| `conversation_export.md` | raw transcript of an earlier AI session (kept; not a status report) |
| `docs/PLUGIN_ISOLATION.md` | isolation, integrity and packaging design (new) |
| `docs/PHASE5_*.md`, `docs/PHASE6_*.md`, `docs/PHASE5_PHASE6_TESTING.md` | Phase 5/6 design and x86 test notes |
| `docs/RASPBERRY_PI4_VERIFICATION.md` | how to run the Pi scripts |
| `docs/phase3_*.md`, `docs/phase4_*.md`, `docs/phase2_model_evidence.md`, `docs/onnxruntime_lsan_investigation.md`, `docs/ARISE_TERMINAL_BRANDING.md`, `docs/architecture.md`, `docs/building.md` | design, acceptance and audit records |
| `validation_logs/` | raw logs, never committed |

**Merged into this report and removed** (all but the two untracked ones remain in git history; the untracked ones were my own earlier drafts)

`ARISE_AI_STATUS_REPORT.md` (untracked draft), `HANDOFF.md` (untracked draft), `ARISE_PROJECT_HANDOFF_REPORT.md`, `ARISE_Status_Report.md`, `PROJECT_STATUS.md`, `RASPBERRY_PI_TODAY_PLAN.md`, `RASPBERRY_PI_VALIDATION.md`, `docs/PHASE5_PHASE6_RASPBERRY_PI4_REPORT.md`, `docs/phase4_final_certification.md`, `docs/phase4_pre_4_4_final_certification.md`, and the two scripts that regenerated old reports (`generate_report.py`, `update_report.py`).

---

## Appendix C: rules from the owner

* Do not push; the owner pushes. No amend, rebase, force-push or author rewrite without approval.
* Ask before `sudo`, package installs, boot or service changes, or anything risking the Pi's data. No SSH changes; never store or print passwords or keys.
* Do not weaken or delete tests, and never overwrite validation logs.
* Label simulated faults and loads; never claim Pi results from x86 runs; do not mark incomplete work as complete.
* Keep the owner's personal email out of repository files and outside services.
