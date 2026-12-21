#!/usr/bin/env bash
# Real-model fault check for plugin process isolation. The faults are SIMULATED
# (kill -9 and SIGSTOP of the worker process) but the model, daemon and recovery
# are real. Needs plugin_isolation: process (set in configs/llm_workload.yaml).
# Usage: isolation_fault_check.sh BUILD_DIR MODEL.gguf OUT_DIR
set -uo pipefail
BUILD=$(realpath "$1"); MODEL=$(realpath "$2"); OUT=$3
REPO=$(cd "$(dirname "$0")/.." && pwd)
mkdir -p "$OUT/plugins" "$OUT/run"; OUT=$(realpath "$OUT"); rm -f "$OUT"/run/*
ln -sf "$BUILD/arise_plugin_llm.so" "$OUT/plugins/"
sed "s#path: [^,]*\.gguf#path: $MODEL#; s/inference_timeout_ms: [0-9]*/inference_timeout_ms: ${TIMEOUT_MS:-20000}/" "$REPO/configs/llm_workload.yaml" > "$OUT/contract.yaml"
export ARISE_PLUGIN_DIR=$OUT/plugins ARISE_RUN_DIR=$OUT/run ARISE_DIAGNOSTICS_PATH=$OUT/run/diagnostics.jsonl ARISE_RELEASE_GRACE_MS=3000
LOG=$OUT/arised.log; fails=0
ok()   { echo "PASS  $1"; }
bad()  { echo "FAIL  $1"; fails=$((fails+1)); }
count() { grep -c "Inference #" "$LOG"; }
wait_inferences() {  # wait_inferences N SECONDS
    for _ in $(seq $(( $2 * 2 ))); do [ "$(count)" -ge "$1" ] && return 0; kill -0 "$PID" 2>/dev/null || return 1; sleep 0.5; done; return 1; }
worker() { pgrep -P "$PID" -f arise-plugin-host | head -1; }

"$BUILD/arised" "$OUT/contract.yaml" > "$LOG" 2>&1 & PID=$!
trap 'kill -9 $PID 2>/dev/null; pkill -9 -P $PID 2>/dev/null' EXIT
for _ in $(seq 100); do grep -q 'Workload ARMED' "$LOG" && break; sleep 0.2; done
kill -USR1 $PID
wait_inferences 2 300 && ok "model loaded and two inferences ran" || bad "no inferences after activation"
echo "INFO  model load to first inferences: see $LOG; temp $(( $(cat /sys/class/thermal/thermal_zone0/temp 2>/dev/null || echo 0) / 1000 )) C"

W=$(worker); n=$(count); t0=$(date +%s.%N)
[ -n "$W" ] && kill -9 "$W" && echo "INFO  killed worker $W after inference $n"
wait_inferences $((n + 2)) 400 && ok "recovered after worker kill: $(printf '%.1f' "$(echo "$(date +%s.%N) - $t0" | bc)") s to two further inferences (includes model reload)" || bad "no recovery after kill"
kill -0 $PID 2>/dev/null && ok "daemon survived the worker kill" || bad "daemon died"

W=$(worker); n=$(count); t0=$(date +%s.%N)
[ -n "$W" ] && kill -STOP "$W" && echo "INFO  froze worker $W (simulated hang), timeout ${TIMEOUT_MS:-20000} ms"
wait_inferences $((n + 2)) 400 && ok "recovered after hang: $(printf '%.1f' "$(echo "$(date +%s.%N) - $t0" | bc)") s to two further inferences" || bad "no recovery after hang"
grep -q "timed out\|cancelled after\|did not answer a probe" "$LOG" && ok "hang was detected (inference timeout or unanswered health probe)" || bad "hang was not detected"
kill -0 $PID 2>/dev/null && ok "daemon survived the hang" || bad "daemon died"

W=$(worker); [ -n "$W" ] && kill -STOP "$W"; sleep 1; t0=$(date +%s.%N)
kill -TERM $PID; for _ in $(seq 200); do kill -0 $PID 2>/dev/null || break; sleep 0.1; done
if kill -0 $PID 2>/dev/null; then bad "SIGTERM with a frozen worker did not end the daemon"; else
   ok "SIGTERM with a frozen worker: daemon exited in $(printf '%.1f' "$(echo "$(date +%s.%N) - $t0" | bc)") s"; fi
pgrep -f "arise-plugin-host.*$OUT" >/dev/null 2>&1 && bad "worker left behind" || ok "no worker left behind"
echo "RESULT: $fails failed"; exit $fails
