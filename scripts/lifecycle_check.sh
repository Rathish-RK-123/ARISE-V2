#!/usr/bin/env bash
# End-to-end lifecycle check of a built arised, run as an ordinary user in
# transient systemd user units. No root, no installation, no system changes.
#
# usage: scripts/lifecycle_check.sh [BUILD_DIR] [OUT_DIR]
#   CYCLES=5 SOAK=60           number of activate cycles, soak seconds
#   NO_SUBGROUP=1              emulate systemd < 254 (no DelegateSubgroup=)
#   ISOLATION=process          run the plugin in a worker process (default: contract value)
#   ENFORCEMENT=off            functional checks on a host without the needed
#                              cgroup controllers; validates NO resource limits
set -u
REPO=$(cd "$(dirname "$0")/.." && pwd)
BUILD=$(cd "${1:-$REPO/build}" && pwd) || exit 2
mkdir -p "${2:-$REPO/validation_logs/lifecycle}"
OUT=$(cd "${2:-$REPO/validation_logs/lifecycle}" && pwd)
CYCLES=${CYCLES:-5}
SOAK=${SOAK:-60}
FAILED=0
PID=""
UNIT="arise-check-$$"

pass() { echo "PASS  $*"; }
fail() { echo "FAIL  $*"; FAILED=$((FAILED + 1)); }
info() { echo "INFO  $*"; }

cleanup() {
    [ -n "$PID" ] && kill -KILL "$PID" 2>/dev/null
    systemctl --user stop "$UNIT.service" 2>/dev/null
}
trap cleanup EXIT

[ -x "$BUILD/arised" ] || { echo "no arised in $BUILD"; exit 2; }

SAMPLE=$REPO/tests/fixtures/timeseries_jena_climate_512x7.csv
# thermal_test_duration_s only matters to older builds, which ran a 300 s step test.
sed -e "s#/var/lib/arise/models/#$REPO/models/#" -e "s/n_measure: 30/n_measure: 30\n    thermal_test_duration_s: 1/" "$REPO/configs/arise.yaml" > "$OUT/contract.yaml"
if [ -n "${ISOLATION:-}" ]; then
    sed -i "s/^  workload_type:.*/&\n  plugin_isolation: $ISOLATION/" "$OUT/contract.yaml"
fi
sed "s/n_measure: 30/n_measure: 1000000/" "$OUT/contract.yaml" > "$OUT/contract-slow.yaml"

cat > "$OUT/launch.sh" <<'EOF'
#!/bin/sh
# Mimics DelegateSubgroup=main inside a delegated scope.
if [ -z "${NO_SUBGROUP:-}" ]; then
    cg=/sys/fs/cgroup$(sed -n 's/^0:://p' /proc/self/cgroup)
    mkdir "$cg/main" && echo $$ > "$cg/main/cgroup.procs" || exit 99
fi
exec "$@"
EOF
chmod +x "$OUT/launch.sh"

[ "${ENFORCEMENT:-required}" = required ] || info "RESOURCE ENFORCEMENT OFF: limits are not validated by this run"
export ARISE_PLUGIN_DIR=$BUILD ARISE_RESOURCE_ENFORCEMENT=${ENFORCEMENT:-required} NO_SUBGROUP="${NO_SUBGROUP:-}"

start_daemon() { # name contract observation-file
    RUN=$OUT/run-$1
    LOG=$OUT/$1.log
    rm -rf "$RUN"; mkdir -p "$RUN"
    ARISE_RUN_DIR=$RUN ARISE_OBSERVATION_DATA_PATH=$3 ARISE_DIAGNOSTICS_PATH=$RUN/diagnostics.jsonl \
        systemd-run --user --scope -q -p Delegate=yes "$OUT/launch.sh" "$BUILD/arised" "$2" > "$LOG" 2>&1 &
    PID=$!
    wait_for 'Workload ARMED' 1 20
}

alive() { [ -n "$PID" ] && kill -0 "$PID" 2>/dev/null && [ "$(awk '/^State:/{print $2}' "/proc/$PID/status" 2>/dev/null)" != Z ]; }
count() { grep -c "$1" "$LOG" 2>/dev/null; }
wait_for() { # pattern occurrences seconds
    for _ in $(seq $(($3 * 10))); do
        [ "$(count "$1")" -ge "$2" ] && return 0
        alive || return 1
        sleep 0.1
    done
    return 1
}
rss() { awk '/^VmRSS:/{print $2}' "/proc/$PID/status"; }
threads() { awk '/^Threads:/{print $2}' "/proc/$PID/status"; }
fds() { ls "/proc/$PID/fd" | wc -l; }
# Plugin worker processes (isolation mode), reported beside the daemon.
workers_rss() {
    local total=0 kb p
    for p in $(pgrep -P "$PID" 2>/dev/null); do
        kb=$(awk '/^VmRSS:/{print $2}' "/proc/$p/status" 2>/dev/null)
        total=$((total + ${kb:-0}))
    done
    echo "$total"
}
cpu_ticks() { awk '{print $14 + $15}' "/proc/$PID/stat"; }
cpu_percent() { # seconds
    local a b
    a=$(cpu_ticks); sleep "$1"; b=$(cpu_ticks)
    awk -v d=$((b - a)) -v s="$1" -v hz="$(getconf CLK_TCK)" 'BEGIN { printf "%.1f", 100 * d / hz / s }'
}
exit_within() { # seconds -> sets STATUS; returns 1 if the daemon had to be killed
    for _ in $(seq $(($1 * 10))); do
        alive || { wait "$PID"; STATUS=$?; PID=""; return 0; }
        sleep 0.1
    done
    kill -KILL "$PID"; wait "$PID"; STATUS=$?; PID=""
    return 1
}

model="no device-tree model"; [ -r /proc/device-tree/model ] && model=$(tr -d '\0' < /proc/device-tree/model)
info "host: $(uname -srm); $model"
export ARISE_DIAGNOSTICS_PATH=$OUT/diagnostics.jsonl
info "systemd $(systemctl --version | awk 'NR==1{print $2}'); NO_SUBGROUP=${NO_SUBGROUP:-0}"

# 1. ARMED holds no device or model
if start_daemon cycles "$OUT/contract.yaml" "$SAMPLE"; then pass "daemon reaches ARMED"; else fail "daemon did not reach ARMED (see $LOG)"; exit 1; fi
sleep 1
held=$(ls -l "/proc/$PID/fd" | grep -cE '/dev/(video|i2c|gpio)|\.onnx')
maps=$(grep -c '\.onnx' "/proc/$PID/maps")
[ "$held" = 0 ] && [ "$maps" = 0 ] && pass "ARMED holds no device node or model file" || fail "ARMED holds $held fds and $maps model mappings"
ARMED_THREADS=$(threads)
info "ARMED rss=$(rss)kB threads=$ARMED_THREADS fds=$(fds) cpu=$(cpu_percent 5)%"

# 2. repeated ACTIVE -> ARMED -> ACTIVE
for i in $(seq "$CYCLES"); do
    n=$(count 'Inference #')
    kill -USR1 "$PID"
    if ! wait_for 'Inference #' $((n + 5)) 30; then fail "cycle $i: no inference after activation"; break; fi
    active="rss=$(rss)kB threads=$(threads) workers_rss=$(workers_rss)kB"
    if [ "$i" -le 2 ] && [ "${ENFORCEMENT:-required}" = required ]; then
        # Resource control must reach the plugin worker, and NOMINAL must not cap the daemon to one core.
        w=$(pgrep -P "$PID" | head -1)
        if [ -n "$w" ]; then
            wcg=$(sed -n 's/^0:://p' "/proc/$w/cgroup"); dcg=$(sed -n 's/^0:://p' "/proc/$PID/cgroup")
            case "$wcg" in *arise-workloads*) wl=1 ;; *) wl=0 ;; esac
            [ "$wl" = 1 ] && [ "$wcg" != "$dcg" ] && pass "worker is limited; the daemon is not (worker $wcg, daemon $dcg)" \
                || fail "worker cgroup '$wcg', daemon cgroup '$dcg': the worker must be the only tenant"
            quota=$(awk '{print $1}' "/sys/fs/cgroup$wcg/cpu.max" 2>/dev/null)
            [ "$quota" = max ] || [ "${quota:-0}" -ge $(( $(nproc) * 100000 )) ] 2>/dev/null \
                && pass "NOMINAL CPU quota is the whole machine (cpu.max=$quota)" || fail "NOMINAL CPU quota is only ${quota:-unknown}"
        else
            info "in-process plugin: no worker to check"
        fi
        c=$(sed -n 's/^0:://p' "/proc/$PID/cgroup"); q=$(awk '{print $1}' /sys/fs/cgroup$c/cpu.max 2>/dev/null)
        info "daemon cgroup $c cpu.max=${q:-n/a}"
    fi
    a=$(count 'resources have been released')
    kill -USR2 "$PID"
    if ! wait_for 'resources have been released' $((a + 1)) 15; then fail "cycle $i: release did not complete"; break; fi
    sleep 0.5
    info "cycle $i: ACTIVE $active | ARMED rss=$(rss)kB threads=$(threads) fds=$(fds) workers_rss=$(workers_rss)kB"
done
alive && pass "$CYCLES activate/release cycles, daemon still running" || fail "daemon exited during cycles"
bad=$(grep -cE 'Resource-control .*failed|Device or resource busy' "$LOG")
[ "$bad" = 0 ] && pass "no cgroup errors" || fail "$bad cgroup error lines"
if alive; then
    # ONNX Runtime keeps a few background threads that come and go. A leaked
    # ARISE thread would add at least one per cycle, so 5+ cycles exceed this.
    [ "$(threads)" -le $((ARMED_THREADS + 4)) ] && pass "ACTIVE threads are released" || fail "threads: $ARMED_THREADS before, $(threads) after"
fi

# 3. memory and CPU while ACTIVE
if alive; then
    n=$(count 'Inference #'); kill -USR1 "$PID"; wait_for 'Inference #' $((n + 25)) 60
    d0=$(rss); w0=$(workers_rss); r0=$((d0 + w0)); n0=$(count 'Inference #')
    cpu=$(cpu_percent "$SOAK")
    d1=$(rss); w1=$(workers_rss); r1=$((d1 + w1)); n1=$(count 'Inference #')
    info "ACTIVE soak ${SOAK}s: inferences=$((n1 - n0)) rss_start=${r0}kB rss_end=${r1}kB growth=$((r1 - r0))kB cpu=${cpu}%"
    info "  split: daemon ${d0} -> ${d1} kB ($((d1 - d0))), workers ${w0} -> ${w1} kB ($((w1 - w0)))"
    info "readings: $(grep -E '"(temp_c|power_w|throttled)"' "$RUN/status.json" | tr -d ' \n')"
    [ $((r1 - r0)) -lt 4096 ] && pass "memory growth below 4 MB during soak" || fail "memory grew $((r1 - r0)) kB"
    kill -TERM "$PID"
    if exit_within 10 && [ "$STATUS" = 0 ]; then pass "SIGTERM while ACTIVE: exit 0"; else fail "SIGTERM while ACTIVE: status $STATUS"; fi
fi

# 4. SIGTERM during calibration
start_daemon calibration "$OUT/contract-slow.yaml" "$SAMPLE"
kill -USR1 "$PID"; wait_for 'Starting calibration' 1 20; sleep 2
kill -TERM "$PID"
if exit_within 10 && [ "$STATUS" = 0 ]; then pass "SIGTERM during calibration: exit 0"; else fail "SIGTERM during calibration: status $STATUS"; fi

# 5. with recovery (the default), losing the input does not kill the daemon
cp "$SAMPLE" "$OUT/observations.csv"
start_daemon recovery "$OUT/contract.yaml" "$OUT/observations.csv"
kill -USR1 "$PID"; wait_for 'Inference #' 5 30
: > "$OUT/observations.csv"
if wait_for 'Workload unavailable after failed recovery' 1 60 && alive; then
    pass "input lost: recovery gave up, daemon stays ARMED"
else
    fail "input lost: daemon did not reach the degraded ARMED state"
fi
kill -TERM "$PID"
if exit_within 10 && [ "$STATUS" = 0 ]; then pass "SIGTERM while degraded: exit 0"; else fail "SIGTERM while degraded: status $STATUS"; fi

# Steps 6 and 7 exercise the fatal path, which recovery now pre-empts.
printf '  recovery: {enabled: false}\n' | cat "$OUT/contract.yaml" - > "$OUT/contract-fatal.yaml"

# 6. fatal error gives a non-zero exit status
cp "$SAMPLE" "$OUT/observations.csv"
start_daemon fatal "$OUT/contract-fatal.yaml" "$OUT/observations.csv"
kill -USR1 "$PID"; wait_for 'Inference #' 5 30
: > "$OUT/observations.csv"
if exit_within 10 && [ "$STATUS" != 0 ]; then pass "fatal error: exit status $STATUS"; else fail "fatal error: exit status $STATUS"; fi
grep -q 'Resource deadlock' "$LOG" && fail "executor self-join deadlock" || pass "no self-join deadlock"

# 7. systemd restarts the daemon after that failure
cp "$SAMPLE" "$OUT/observations.csv"
SUB=(); [ -z "$NO_SUBGROUP" ] && SUB=(-p DelegateSubgroup=main)
mkdir -p "$OUT/run-restart"
if systemd-run --user -q --unit="$UNIT" -p Delegate=yes "${SUB[@]}" -p Restart=on-failure -p RestartSec=1 \
    -p RestartPreventExitStatus=100 \
    --setenv=ARISE_PLUGIN_DIR="$BUILD" --setenv=ARISE_RUN_DIR="$OUT/run-restart" \
    --setenv=ARISE_RESOURCE_ENFORCEMENT=required --setenv=ARISE_OBSERVATION_DATA_PATH="$OUT/observations.csv" \
    --setenv=ARISE_DIAGNOSTICS_PATH="$OUT/run-restart/diagnostics.jsonl" \
    "$BUILD/arised" "$OUT/contract-fatal.yaml"; then
    sleep 2; systemctl --user kill --kill-whom=main -s USR1 "$UNIT"; sleep 5
    : > "$OUT/observations.csv"; sleep 1; cp "$SAMPLE" "$OUT/observations.csv"; sleep 4
    restarts=$(systemctl --user show -p NRestarts --value "$UNIT")
    state=$(systemctl --user is-active "$UNIT")
    [ "$restarts" -ge 1 ] && [ "$state" = active ] && pass "systemd restarted the daemon ($restarts restart, $state)" ||
        fail "restart: NRestarts=$restarts state=$state"
    systemctl --user stop "$UNIT"
else
    fail "could not start the transient service"
fi

echo
[ "$FAILED" = 0 ] && echo "RESULT: all checks passed" || echo "RESULT: $FAILED check(s) failed"
exit $((FAILED > 0))
