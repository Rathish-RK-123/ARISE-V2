#!/usr/bin/env bash
# Phase 6 benchmark: every load shape, with the predictive manager disabled (the
# no-change baseline), observing, and adapting. Takes about an hour with the
# defaults. CPU load is SIMULATED by `yes` processes. Run on a quiet machine.
# Usage: predictive_benchmark.sh BUILD_DIR MODEL.gguf OUT_DIR [SECONDS_PER_RUN]
# Env: LOADS="steady pulses ramp mixed"  which load shapes to run
#      COOL_C=60 COOL_MAX_S=1200         before each run wait until the SoC is
#                                        below COOL_C (or the wait runs out), so a
#                                        hot start does not trip the thermal limit.
#                                        Skipped when no thermal zone is readable.
set -euo pipefail
BUILD=$1; MODEL=$2; OUT=$3; SECS=${4:-270}
HERE=$(cd "$(dirname "$0")" && pwd)
mkdir -p "$OUT"
LOADS=${LOADS:-steady pulses ramp mixed}
COOL_C=${COOL_C:-60}; COOL_MAX_S=${COOL_MAX_S:-1200}
cool_down() {
    local zone=/sys/class/thermal/thermal_zone0/temp waited=0 t
    [ -r "$zone" ] || return 0
    while t=$(( $(cat "$zone") / 1000 )); [ "$t" -ge "$COOL_C" ] && [ "$waited" -lt "$COOL_MAX_S" ]; do
        sleep 10; waited=$(( waited + 10 ))
    done
    echo "   start temperature ${t} C after ${waited} s of cooling"
}
for load in $LOADS; do
    seconds=$SECS; [ "$load" = mixed ] && seconds=$(( SECS + 60 ))
    for mode in disabled observe adapt; do
        dir="$OUT/$load-$mode"
        echo "== $load / $mode ($seconds s)"
        cool_down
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
