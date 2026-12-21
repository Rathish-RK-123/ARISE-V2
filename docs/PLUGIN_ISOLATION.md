# Plugin isolation, integrity and packaging

Design reference. Current status and test results are in `ARISE_STATUS_REPORT.md`.

## Why

A plugin runs inside `arised` when it is `dlopen`ed. A segfault or `abort()` in a plugin or in
its backend library (ONNX Runtime, llama.cpp) therefore ends the daemon, a hung synchronous
`infer` call blocks it (`PluginBackendWrapper::wait` cannot enforce a timeout on a call that is
already running), and memory the allocator keeps after a model is freed stays in the daemon
for good.

## Modes

`plugin_isolation: in_process | process` in the contract. `ARISE_PLUGIN_ISOLATION` overrides it.
`in_process` is the default and behaves as before. `process` loads each plugin in its own
worker process.

## Process mode

* `arise-plugin-host <plugin.so>` is a small executable installed next to `arised`
  (`ARISE_PLUGIN_HOST` overrides the path). It `dlopen`s the plugin, checks ABI and API versions
  **before** calling `create`, and serves requests.
* `arised` talks to it over two `socketpair`s (fd 3: lifecycle, inference and data; fd 4: health
  probes and actions, so a probe works while an inference is running). The wire format is a
  length-prefixed binary frame; see `src/wal/isolation_wire.hpp`. Tensors are copied through the
  socket, which is acceptable for the sizes ARISE handles today (see the measured cost in the
  status report).
* `PluginWrapper` exposes the same C ABI symbols as before, bound to proxy functions
  (`src/wal/isolated_plugin.cpp`). Everything above the wrapper is unchanged.
* The worker ignores `SIGINT`, `SIGTERM`, `SIGUSR1`, `SIGUSR2`, `SIGHUP`, `SIGQUIT` and `SIGPIPE`,
  so a signal sent to the daemon's process group does not interrupt a backend call. It exits
  when its control socket closes (`_exit`, no destructors).

### Fault containment

| Event | What the daemon does |
|---|---|
| Worker exits or is killed | The call returns `kWorkerCrashed` (-1001). The log line is `plugin worker crashed (signal N)`. The inference is reported as a backend failure and the existing recovery logic takes over. |
| A call exceeds its deadline | The worker is killed and reaped; `kWorkerTimeout` (-1002); `plugin worker was cancelled after ...`. Deadlines: `recovery.inference_timeout_ms` for inference, 120 s for model load, 30 s for other calls. |
| First call after a worker died | A new worker is started and `initialize`, `configure`, `acquire`, `start` are replayed. The call that triggered it returns `kWorkerRestarted` (-1003): handles from the old worker are gone, so the model must be loaded again. |
| Deactivation or SIGTERM during a call | `interrupt(grace)` gives the call `ARISE_RELEASE_GRACE_MS` (default 10 000) to finish, then the worker is killed. Shutdown is no longer held hostage by a hung backend. |
| `release()` | The worker exits. All memory, threads and file descriptors of the plugin and its libraries return to the kernel. |

A worker that fails to start is reported as a load failure of that plugin only.

### Resource accounting

Only the worker is the workload's cgroup tenant, so CPU and memory limits apply to the plugin and nothing else. The daemon (control loop, safety layer, recovery) stays in the `main` cgroup, unthrottled by the workload's quota. A restarted worker is attached to the cgroup before it is used (a spawn hook); if the attach fails the worker is killed and the load fails.
Its CPU time is added to the workload's CPU time, and its resident memory to the workload's
RSS, so the predictive manager does not treat a worker's load as external.

## Plugin integrity

`PluginManager` verifies every plugin file against a list in `sha256sum` format before loading
it:

1. `ARISE_PLUGIN_TRUST_FILE`, else `<plugin dir>/trusted.sha256` if it exists.
2. A named list that cannot be read trusts nothing.
3. A plugin that is not listed, or whose hash differs, is not loaded (error log line
   `Integrity check failed, not loading`).
4. With no list at all, plugins load and a warning is logged.

`cmake --install` writes `plugins/trusted.sha256` for the installed plugins. This detects
accidental corruption and replacement of a plugin file **by someone who cannot also edit the
list**. It is not a signature: anyone who can write to the plugin directory can also rewrite the
list. Real signature verification would need a public key held outside that directory; it is not
implemented.

## Packaging

`cmake --install` installs, under `<prefix>/lib/arise`:

* `plugins/arise_plugin_*.so` and `plugins/trusted.sha256`
* `llama/` with the llama.cpp and ggml shared libraries, when the language-model plugin is built.
  The plugin's `RPATH` is `$ORIGIN/../llama`, so it needs nothing from a build or home directory.
* `arise-plugin-host` beside `arised`.

`systemd/arised.service.in` keeps `ProtectHome=yes`: the service reads models from
`/var/lib/arise/models`, so a model in a user's home directory must be copied there.
