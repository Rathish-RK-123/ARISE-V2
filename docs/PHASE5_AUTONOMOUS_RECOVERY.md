# Phase 5: autonomous recovery

## Behaviour change

Recovery is **on by default**. Input, inference and resource errors no longer end the daemon. A workload that cannot be recovered is released and left **ARMED** with health `DEGRADED`; the process keeps running, so systemd will not restart it. Monitor `health_state` in `status.json`. `recovery: {enabled: false}` restores the old fail-and-exit behaviour.

## Levels

| Level | Action | Notes |
|---|---|---|
| 0 Observe | record and gather evidence | failures below the threshold |
| 1 Adapt | run at 1 Hz | scheduling priority is not changed |
| 2 Restart | reload the backend and models | |
| 3 Reinitialise | plugin stop, release, acquire, start, then reload | skipped for plugins declaring `no_auto_restart` |
| 4 Safe degraded | stop retrying, release the workload, stay ARMED | needs `SIGUSR1` |

Input and plugin faults skip level 2. Allocation faults skip level 3.

## Verification

An action is not a recovery. It counts only after `verify_successes` consecutive successful inferences before `verify_timeout_s`, and a passing health probe where the plugin offers one. A new failure during verification escalates.

## Limits (contract `recovery:` block)

| Key | Default |
|---|---|
| `failure_threshold` | 3 consecutive failures |
| `verify_successes` / `verify_timeout_s` | 5 / 60 |
| `max_backend_restarts` / `max_workload_restarts` | 2 / 1 |
| `max_activation_retries` | 2 |
| `backoff_initial_ms` / `backoff_max_ms` | 1000 (doubling) / 30000 |
| `max_episodes` / `episode_window_s` | 3 in 600 s, then stop |
| `inference_timeout_ms` | 30000 |

## Coordination with other controls

1. The thermal safety trip and policy shutdown always win.
2. While the thermal state is EMERGENCY or SHUTDOWN, restarts are deferred.
3. The loop runs at the **lowest** of the thermal, sensor-fault and recovery rates.
4. Losing required resource limits stops the workload.
5. `SIGUSR2` and `SIGTERM` interrupt backoff and cancel pending activation retries.

Recovery runs on the executor thread, which owns the backend, so two recoveries cannot overlap. The retry budget resets when an operator reactivates the workload.

## Plugin interface

The C ABI gains one optional symbol, `arise_plugin_health_check` (1 healthy, 0 unhealthy, negative unknown). Existing plugins load unchanged and are monitored without it. No plugin shipped here implements it yet. The C++ `WorkloadPlugin` class gains `health_check()` and `supports_restart()`.

## What it cannot do

- **A hung synchronous backend cannot be interrupted.** The daemon's plugin bridge is synchronous. The stall is reported, but release and `SIGTERM` wait for the call to return; systemd's stop timeout is the last resort.
- A request still running after an asynchronous timeout blocks restarts; the workload stays ACTIVE and idle until the daemon is restarted.
- A crash (segfault) in a backend or plugin kills the process. There is no process isolation; systemd restart is the only recovery.
- A plugin call that blocks during restart is not bounded.

## Containment with plugin isolation

With `plugin_isolation: process` a plugin crash, a hang past `inference_timeout_ms`, or a worker killed from outside is reported as a backend failure (`plugin worker crashed`, `plugin worker timed out and was killed`, `plugin worker was restarted; the model must be reloaded`) and goes through the recovery steps above; the daemon itself keeps running. Without isolation these still end the daemon (crash) or block it (hang). See [PLUGIN_ISOLATION.md](PLUGIN_ISOLATION.md).
