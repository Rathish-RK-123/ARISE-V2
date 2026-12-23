#!/usr/bin/env bash
# Two independent arised daemons, each with its own isolated plugin worker and
# real model, run at the same time. At the midpoint the worker of daemon A is
# killed (SIMULATED fault). Daemon B must keep inferring and A must recover.
# Usage: concurrent_workload_check.sh BUILD_DIR MODEL.gguf OUT_DIR [SECONDS]
# Env: ENFORCED=1  run both daemons with kernel resource enforcement, each in its own delegated scope
set -uo pipefail
BUILD=$(realpath "$1"); MODEL=$(realpath "$2"); OUT=$3; SECS=${4:-240}
REPO=$(cd "$(dirname "$0")/.." && pwd)
mkdir -p "$OUT"; OUT=$(realpath "$OUT")
declare -A PID
for w in A B; do
    d=$OUT/$w; mkdir -p "$d/plugins" "$d/run"; rm -f "$d"/run/*
    ln -sf "$BUILD/arise_plugin_llm.so" "$d/plugins/"
    sed "s#path: [^,]*\.gguf#path: $MODEL#" "$REPO/configs/llm_workload.yaml" > "$d/contract.yaml"
    ( export ARISE_PLUGIN_DIR=$d/plugins ARISE_RUN_DIR=$d/run ARISE_DIAGNOSTICS_PATH=$d/run/diagnostics.jsonl
      if [ -n "${ENFORCED:-}" ]; then
          # Kernel limits on: each daemon needs its own delegated cgroup scope, as it has
          # as a systemd service. Two daemons in one scope collide on the cgroup name.
          export ARISE_RESOURCE_ENFORCEMENT=required
          exec systemd-run --user --scope -q -p Delegate=yes sh -c \
              'cg=/sys/fs/cgroup$(sed -n "s/^0:://p" /proc/self/cgroup); mkdir "$cg/main" && echo $$ > "$cg/main/cgroup.procs" && exec "$@"' \
              sh "$BUILD/arised" "$d/contract.yaml" > "$d/arised.log" 2>&1
      fi
      exec "$BUILD/arised" "$d/contract.yaml" > "$d/arised.log" 2>&1 ) & PID[$w]=$!
done
trap 'kill -9 ${PID[A]} ${PID[B]} 2>/dev/null; pkill -9 -P ${PID[A]} 2>/dev/null; pkill -9 -P ${PID[B]} 2>/dev/null' EXIT
for w in A B; do for _ in $(seq 100); do grep -q 'Workload ARMED' "$OUT/$w/arised.log" && break; sleep 0.2; done; kill -USR1 ${PID[$w]}; done
n() { grep -c "Inference #" "$OUT/$1/arised.log"; }
sleep $(( SECS / 2 ))
a0=$(n A); b0=$(n B); W=$(pgrep -P "${PID[A]}" -f arise-plugin-host | head -1)
echo "INFO  midpoint: A=$a0 B=$b0 inferences; killing A's worker $W"; kill -9 "$W"
sleep $(( SECS / 2 ))
a1=$(n A); b1=$(n B); fails=0
echo "INFO  end: A=$a1 B=$b1 inferences; temp $(( $(cat /sys/class/thermal/thermal_zone0/temp 2>/dev/null || echo 0) / 1000 )) C"
kill -0 ${PID[A]} 2>/dev/null && echo "PASS  daemon A survived its worker's death" || { echo "FAIL  daemon A died"; fails=1; }
kill -0 ${PID[B]} 2>/dev/null && echo "PASS  daemon B unaffected" || { echo "FAIL  daemon B died"; fails=1; }
[ $((b1 - b0)) -ge 3 ] && echo "PASS  B kept inferring during and after A's fault ($((b1 - b0)) inferences)" || { echo "FAIL  B stalled ($((b1 - b0)))"; fails=1; }
[ $((a1 - a0)) -ge 1 ] && echo "PASS  A recovered on its own ($((a1 - a0)) inferences after the kill)" || { echo "FAIL  A did not recover"; fails=1; }
echo "RESULT: $fails failed"; exit $fails
