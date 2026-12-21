#!/usr/bin/env bash
# Phase 6 benchmark: every load shape, with the predictive manager disabled (the
# no-change baseline), observing, and adapting. Takes about an hour with the
# defaults. CPU load is SIMULATED by `yes` processes. Run on a quiet machine.
# Usage: predictive_benchmark.sh BUILD_DIR MODEL.gguf OUT_DIR [SECONDS_PER_RUN]
set -euo pipefail
BUILD=$1; MODEL=$2; OUT=$3; SECS=${4:-270}
HERE=$(cd "$(dirname "$0")" && pwd)
mkdir -p "$OUT"
for load in steady pulses ramp mixed; do
    seconds=$SECS; [ "$load" = mixed ] && seconds=$(( SECS + 60 ))
    for mode in disabled observe adapt; do
        dir="$OUT/$load-$mode"
        echo "== $load / $mode ($seconds s)"
        "$HERE/predictive_eval.sh" "$BUILD" "$MODEL" "$dir" "$mode" "$seconds" "$load" > "$dir.txt" 2>&1 || echo "run failed: see $dir.txt"
        sleep 5
    done
done
python3 - "$OUT" <<'PY'
import json, sys
from pathlib import Path
out = Path(sys.argv[1])
rows = []
for load in ("steady", "pulses", "ramp", "mixed"):
    for mode in ("disabled", "observe", "adapt"):
        f = out / f"{load}-{mode}" / "summary.json"
        if f.exists():
            rows.append(json.loads(f.read_text()))
print("| load | mode | inferences | latency mean / p95 ms | daemon CPU % | slowdowns (load / no load) | s to first slowdown |")
print("|---|---|---|---|---|---|---|")
for r in rows:
    lat = r.get("latency_ms", {})
    print(f"| {r['load']} | {r['mode']} | {r['inferences']} | {lat.get('mean')} / {lat.get('p95')} | {r.get('daemon_cpu_pct_of_one_core')} | "
          f"{r.get('slowdowns_during_load')} / {r.get('slowdowns_without_load')} | {r.get('seconds_from_load_start_to_slowdown')} |")
print()
print("| load | metric | MAE forecast | MAE no change | TP | FP | TN | FN |")
print("|---|---|---|---|---|---|---|---|")
for r in rows:
    if r["mode"] != "observe":
        continue
    for metric, v in (r.get("forecast") or {}).items():
        print(f"| {r['load']} | {metric} | {v['mae']} | {v['naive_mae']} | {v['tp']} | {v['fp']} | {v['tn']} | {v['fn']} |")
PY
