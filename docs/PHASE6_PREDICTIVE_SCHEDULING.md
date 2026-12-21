# Phase 6: predictive scheduling and adaptation

## Decision order

`PolicyEngine::select_proactive` applies, in order:

1. A workload being recovered is left as it is.
2. A `critical` workload is never slowed.
3. With `adapt: false`, risk is only recorded.
4. `consecutive` risky forecasts raise the level by one, at most 2, and not again within `horizon_s`.
5. After `clear_s` of calm the level drops by one.

The resulting rate can only be **lowered** further by thermal, sensor-fault and recovery limits, never raised.

## Levels and scheduler

| Level | CPU budget for the workload |
|---|---|
| 0 | unrestricted |
| 1 | half of what it used unrestricted |
| 2 | a quarter |

`plan_rates` turns the budget into an inference rate: critical workloads first, then by priority, none below `min_rate_hz`. The daemon runs **one** workload, so the multi-workload ordering is covered by unit tests only.

The budget uses timings measured while unrestricted. Using slowed timings caused a feedback loop (slower runs take longer, which slowed them again); this was found in testing and fixed.

The only action is the inference rate. Scheduling priority, model choice and memory limits are not changed by forecasts.

## Records

`proactive_slowdown` and `proactive_relax` go to `diagnostics.jsonl` with the metric, current and predicted values, limit and confidence. `horizon_s` later, `prediction_outcome` records whether the pressure was seen. Once ARISE has intervened, this cannot show what would have happened otherwise.

## Observed effect (x86_64, simulated load)

At level 2, with external load off and on, the daemon used about 1.0 and 2.0 CPU cores instead of about 4, and ran 0.25-0.28 inferences per second instead of about 1.5. This yields CPU to other work. It did not bring system CPU under the limit, because the load came from other processes.

## Raspberry Pi 4: do not enable adaptation yet

On four cores TinyLlama's own threads push CPU to 100 %, which the CPU rule reads as pressure. In a Pi run ARISE slowed itself twice, both predictions proved wrong, and it never relaxed. This was fixed on x86 on 21 Dec (the CPU rule now looks at load outside ARISE) but **has not been checked on the Pi**; keep `adapt: false` there until it has. See [the status report](../ARISE_STATUS_REPORT.md).
