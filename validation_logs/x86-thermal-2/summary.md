# Thermal experiment: no device-tree model

**Not a Raspberry Pi. This is not Pi validation.**

Idle 55.0 C, throttle 56.0 C, recover 54.0 C. Current/power: NOT MEASURED.

| Quantity | A (no adaptation) | B+C (adaptation) |
|---|---|---|
| seconds | 90.2 | 180.4 |
| temp_c_avg | 55.77 | 55.28 |
| temp_c_peak | 56.0 | 56.0 |
| daemon_cpu_pct_avg | 131.4 | 26.7 |
| system_cpu_pct_avg | 10.2 | 3.7 |
| rss_kb_avg | 50128 | 50274 |
| rss_kb_peak | 50540 | 50676 |
| firmware_throttle_values | ['unavailable'] | ['unavailable'] |
| inference rate by state (Hz) | {'NOMINAL': 4.99} | {'REDUCE_INFERENCE_FREQUENCY': 1.0} |

Detection latency: not measurable (already above the limit at activation). Adaptation latency: 1.008 s.
CPU and temperature by state, A: {'NOMINAL': {'samples': 90, 'daemon_cpu_pct_avg': 131.4, 'temp_c_avg': 55.77}}
CPU and temperature by state, B: {'REDUCE_INFERENCE_FREQUENCY': {'samples': 180, 'daemon_cpu_pct_avg': 26.7, 'temp_c_avg': 55.28}}
Transitions in B: [('NOMINAL', 'REDUCE_INFERENCE_FREQUENCY')]

| Check | Result |
|---|---|
| baseline_free_of_adaptation | PASS |
| adaptation_triggered | PASS |
| inference_rate_reduced | PASS |
| rate_restored_after_cooling | NOT TESTED |
| temperature_comparison | INCONCLUSIVE (workload heats the board by under 3 C) |
| current_and_power | NOT MEASURED |
| clean_exit | PASS |
