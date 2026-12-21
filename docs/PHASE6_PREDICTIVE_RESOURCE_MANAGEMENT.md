# Phase 6: predictive resource management

Status: **experimental**. It runs and it acts, but on the loads tested so far its forecasts are no better than assuming nothing changes. See [measured accuracy](#measured-accuracy).

## What it does

Every `sample_ms` (1 s) a sampler thread reads system CPU use, available memory, CPU clock and the Raspberry Pi under-voltage alarm. Temperature comes from the existing telemetry, latency and process CPU time from each inference. A value that cannot be read is left out, never set to zero. History is kept in memory (600 samples); nothing new is written to a database.

## Forecasting

For CPU, memory, temperature and latency, `horizon_s` ahead:

- **Trend:** level-and-trend (Holt) smoothing, time-aware.
- **No change:** the current value.

Each metric tracks the recent error of both and uses the trend only while the trend is better. The status shows which `method` produced each figure. Each forecast is later compared with reality: mean absolute error, the same for "no change", and true/false positives and negatives against the risk limit.

Confidence is `insufficient` (too few samples), `low`, or `medium` (30 checked forecasts and better than no change). There is no `high`.

Not forecast: queue depth, because the executor runs one request at a time and has no queue.

## Enabling it

Off by default. In the contract:

```yaml
predictive:
  enabled: true       # forecast and record
  adapt: false        # true: also slow the workload
  critical: false     # true: never slow this workload
  horizon_s: 10
  cpu_high_pct: 90
  mem_available_min_mb: 512
  temp_high_c: 75
  latency_factor: 1.5 # over the workload's own early median
  cpu_external_pct: 30 # CPU limit for load outside ARISE (0-100)
```

### What counts as CPU pressure

The CPU figure is the load **outside ARISE**: system CPU minus the CPU used by the daemon and its plugin worker. A workload's own load is never pressure. A CPU risk needs the predicted outside load to reach `cpu_external_pct` and, together with the workload's own demand (from its unrestricted timings), `cpu_high_pct`. If ARISE's own use cannot be read, the old whole-system figure and `cpu_high_pct` apply. `predictive.json` reports `cpu_signal` (`external` or `total`), `self_cpu_pct`, `workload_cpu_pct` (the plugin worker) and `overhead_cpu_pct` (the daemon). The first version of this rule was found on a Raspberry Pi to slow TinyLlama for its own load; the correction is tested on x86 only.

`arise-status` prints the latest forecasts; they are also in `predictive.json` in the run directory.

## Measured accuracy

x86_64 (16 logical CPUs), ARISE running TinyLlama, 270 s per run, **simulated** CPU load from `yes` processes, horizon 10 s. Mean absolute error, forecaster / no change:

| Load | CPU (points) | Latency (ms) | Temperature (C) |
|---|---|---|---|
| Pulses, plain trend (rejected) | 31.3 / 23.8 | 1185 / 860 | 1.24 / 0.82 |
| Pulses, with method selection | 23.9 / 23.9 | 920 / 840 | 0.99 / 0.75 |
| Ramps, with method selection | 15.2 / 15.5 | 354 / 242 | 1.31 / 0.94 |

With method selection, CPU forecasts for pulses crossed the 90 % limit with 75 true positives, 40 false positives and 40 misses. That is mostly the threshold applied to the current value, not anticipation. Raw trend extrapolation was clearly harmful and is why method selection exists. In one shorter run memory did better than no change (11 / 21 MB), which is too little data to claim anything.

Not measured: prediction and adaptation latency as separate figures (a decision is taken on each 1 s sample and applies from the next inference), and the sampler's own CPU cost in isolation.
