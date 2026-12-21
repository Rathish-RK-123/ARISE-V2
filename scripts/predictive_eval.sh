#!/usr/bin/env bash
# Runs arised with the language-model workload and records how its forecasts
# compare with what happened. Optional CPU-load pulses are SIMULATED contention.
# Usage: predictive_eval.sh BUILD_DIR MODEL.gguf OUT_DIR [disabled|observe|adapt] [SECONDS] [pulses|ramp|steady|mixed]
# MAX_TEMP_C=NN overrides the contract's throttle temperature for this run.
# "disabled" turns the predictive manager off: the no-change baseline for throughput and latency.
# Also writes load_events.txt (epoch ms of every load change) and summary.json (scripts/predictive_summary.py).
set -euo pipefail
BUILD=$(realpath "$1"); MODEL=$(realpath "$2"); OUT=$3; MODE=${4:-observe}; SECONDS_TOTAL=${5:-180}; LOAD=${6:-steady}
REPO=$(cd "$(dirname "$0")/.." && pwd)
mkdir -p "$OUT/plugins" "$OUT/run"; OUT=$(realpath "$OUT"); rm -f "$OUT"/run/*
ln -sf "$BUILD/arise_plugin_llm.so" "$OUT/plugins/"
sed "s#path: [^,]*\.gguf#path: $MODEL#" "$REPO/configs/llm_workload.yaml" > "$OUT/contract.yaml"
[ -n "${MAX_TEMP_C:-}" ] && sed -i "s/max_temp_c: [0-9.]*/max_temp_c: $MAX_TEMP_C/" "$OUT/contract.yaml"
[ "$MODE" = adapt ] && sed -i 's/adapt: false/adapt: true/' "$OUT/contract.yaml"
[ "$MODE" = disabled ] && sed -i 's/predictive: {enabled: true/predictive: {enabled: false/' "$OUT/contract.yaml"
: > "$OUT/load_events.txt"
export ARISE_PLUGIN_DIR=$OUT/plugins ARISE_RUN_DIR=$OUT/run ARISE_DIAGNOSTICS_PATH=$OUT/run/diagnostics.jsonl

HOGS=()
note() { echo "$(date +%s%3N) $1" >> "$OUT/load_events.txt"; }
stop_load() { [ ${#HOGS[@]} -eq 0 ] || { kill "${HOGS[@]}" 2>/dev/null || true; note off; }; HOGS=(); }
"$BUILD/arised" "$OUT/contract.yaml" > "$OUT/arised.log" 2>&1 & PID=$!
trap 'stop_load; kill $PID 2>/dev/null || true' EXIT
for _ in $(seq 100); do grep -q 'Workload ARMED' "$OUT/arised.log" && break; sleep 0.2; done
kill -USR1 $PID

echo "t_s,daemon_cpu_ticks,rss_kb,threads,temp_c,level,inferences,load" > "$OUT/series.csv"
start=$(date +%s)
while t=$(( $(date +%s) - start )); [ $t -lt "$SECONDS_TOTAL" ]; do
    kill -0 $PID || { echo "daemon exited"; break; }
    # 30 s of load in every 60 s, after 45 s of undisturbed baseline.
    if [ "$LOAD" = pulses ] && [ $t -ge 45 ] && [ $(( (t - 45) % 60 )) -lt 30 ]; then
        [ ${#HOGS[@]} -gt 0 ] || { note on; for _ in $(seq "$(nproc)"); do yes > /dev/null & HOGS+=($!); done; }
    elif [ "$LOAD" = mixed ] && [ $t -ge 45 ]; then
        # A ramp for 160 s, a quiet spell, then bursts: the shapes arrive in turn.
        u=$(( t - 45 ))
        if [ $u -lt 160 ]; then phase=$(( u % 80 )); [ $phase -lt 40 ] || phase=$(( 80 - phase )); want=$(( $(nproc) * phase / 40 ))
        elif [ $u -lt 200 ]; then want=0
        elif [ $(( (u - 200) % 60 )) -lt 20 ]; then want=$(nproc); else want=0; fi
        while [ ${#HOGS[@]} -lt $want ]; do [ ${#HOGS[@]} -gt 0 ] || note on; yes > /dev/null & HOGS+=($!); done
        while [ ${#HOGS[@]} -gt $want ]; do kill "${HOGS[-1]}" 2>/dev/null || true; unset 'HOGS[-1]'; [ ${#HOGS[@]} -gt 0 ] || note off; done
    elif [ "$LOAD" = ramp ] && [ $t -ge 45 ]; then
        # Every 80 s: add load over 40 s, then take it away over 40 s.
        phase=$(( (t - 45) % 80 )); [ $phase -lt 40 ] || phase=$(( 80 - phase ))
        want=$(( $(nproc) * phase / 40 ))
        while [ ${#HOGS[@]} -lt $want ]; do [ ${#HOGS[@]} -gt 0 ] || note on; yes > /dev/null & HOGS+=($!); done
        while [ ${#HOGS[@]} -gt $want ]; do kill "${HOGS[-1]}" 2>/dev/null || true; unset 'HOGS[-1]'; [ ${#HOGS[@]} -gt 0 ] || note off; done
    else
        stop_load
    fi
    printf '%s,%s,%s,%s,%s,%s,%s,%s\n' "$t" "$(awk '{print $14+$15}' /proc/$PID/stat)" \
        "$(awk '/VmRSS/{print $2}' /proc/$PID/status)" "$(awk '/Threads/{print $2}' /proc/$PID/status)" \
        "$(awk '{printf "%.1f", $1/1000}' /sys/class/thermal/thermal_zone0/temp 2>/dev/null)" \
        "$(sed -n 's/.*"level": \([0-9]\).*/\1/p' "$OUT/run/predictive.json" 2>/dev/null)" \
        "$(grep -c 'Inference #' "$OUT/arised.log" || true)" "${#HOGS[@]}" >> "$OUT/series.csv"
    cp "$OUT/run/predictive.json" "$OUT/last-forecast.json" 2>/dev/null || true
    sleep 2
done
stop_load
kill -TERM $PID; status=0; wait $PID || status=$?
trap - EXIT
echo "daemon exit status: $status"
echo "inferences: $(grep -c 'Inference #' "$OUT/arised.log" || true)"
grep -o '{"metric.*}' "$OUT/last-forecast.json" || echo "no forecasts recorded"
for e in proactive_slowdown proactive_relax prediction_outcome pressure_not_observed fault_detected; do
    echo "$e: $(cat "$OUT/run/diagnostics.jsonl" 2>/dev/null | grep -c "$e" || true)"
done
python3 "$(dirname "$0")/predictive_summary.py" "$OUT" "$MODE" "$LOAD" > "$OUT/summary.json" || true
