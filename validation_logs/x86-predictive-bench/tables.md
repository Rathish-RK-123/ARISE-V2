== steady / disabled (270 s)
== steady / observe (270 s)
== steady / adapt (270 s)
== pulses / disabled (270 s)
== pulses / observe (270 s)
== pulses / adapt (270 s)
== ramp / disabled (270 s)
== ramp / observe (270 s)
== ramp / adapt (270 s)
== mixed / disabled (330 s)
== mixed / observe (330 s)
== mixed / adapt (330 s)
| load | mode | inferences | latency mean / p95 ms | daemon CPU % | slowdowns (load / no load) | s to first slowdown |
|---|---|---|---|---|---|---|
| steady | disabled | 407 | 659.1 / 683.4 | 0.6 | 0 / 0 | [] |
| steady | observe | 408 | 657.2 / 691.5 | 0.7 | 0 / 0 | [] |
| steady | adapt | 319 | 730.6 / 961.5 | 0.7 | 0 / 3 | [] |
| pulses | disabled | 272 | 987.1 / 2858.5 | 0.4 | 0 / 0 | [None, None, None, None] |
| pulses | observe | 266 | 1005.8 / 3235.8 | 0.5 | 0 / 0 | [None, None, None, None] |
| pulses | adapt | 116 | 1547.3 / 4279.1 | 0.5 | 1 / 1 | [4.1, None, None, None] |
| ramp | disabled | 324 | 829.5 / 1585.2 | 0.5 | 0 / 0 | [None, None, None] |
| ramp | observe | 329 | 818.8 / 1421.5 | 0.6 | 0 / 0 | [None, None, None] |
| ramp | adapt | 150 | 910.9 / 1577.9 | 0.4 | 4 / 1 | [16.6, 20.9, 19.4] |
| mixed | disabled | 411 | 797.7 / 1494.6 | 0.5 | 0 / 0 | [None, None, None, None] |
| mixed | observe | 404 | 811.0 / 1540.3 | 0.6 | 0 / 0 | [None, None, None, None] |
| mixed | adapt | 162 | 1034.1 / 2461.9 | 0.5 | 5 / 1 | [12.8, 22.0, 7.7, None] |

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
BENCH_DONE
