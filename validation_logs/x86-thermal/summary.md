# Thermal experiment: no device-tree model

**Not a Raspberry Pi. This is not Pi validation.**

Idle 57.0 C, throttle 57.0 C, recover 55.0 C. Current/power: NOT MEASURED.

| Quantity | A (no adaptation) | B+C (adaptation) |
|---|---|---|
| seconds | 120.2 | 240.5 |
| temp_c_avg | 57.06 | 54.95 |
| temp_c_peak | 58.0 | 57.0 |
| daemon_cpu_pct_avg | 69.6 | 87.4 |
| system_cpu_pct_avg | 5.4 | 6.9 |
| rss_kb_avg | 50794 | 50455 |
| rss_kb_peak | 51148 | 50588 |
| firmware_throttle_values | ['unavailable'] | ['unavailable'] |
| inference rate by state (Hz) | {'NOMINAL': 4.99} | {'REDUCE_INFERENCE_FREQUENCY': 1.0, 'NOMINAL': 4.99} |

Detection latency: None s. Adaptation latency: 1.009 s.
Transitions in B: [('NOMINAL', 'REDUCE_INFERENCE_FREQUENCY'), ('REDUCE_INFERENCE_FREQUENCY', 'NOMINAL')]

| Check | Result |
|---|---|
| baseline_free_of_adaptation | PASS |
| adaptation_triggered | PASS |
| inference_rate_reduced | PASS |
| rate_restored_after_cooling | PASS |
| temperature_comparison | INCONCLUSIVE (workload heats the board by under 3 C) |
| current_and_power | NOT MEASURED |
| clean_exit | PASS |
