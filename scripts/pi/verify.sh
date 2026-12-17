#!/usr/bin/env bash
# Run ON THE RASPBERRY PI. Records the platform, builds, tests, checks the
# daemon lifecycle and runs the thermal experiment. Changes nothing outside the
# repository; needs no sudo.
set -u
cd "$(dirname "$0")/../.." || exit 2
model=$(tr -d '\0' < /proc/device-tree/model 2>/dev/null)
case "$model" in
    *"Raspberry Pi"*) ;;
    *) echo "BLOCKED: not a Raspberry Pi (${model:-no device-tree model})"; exit 2 ;;
esac
OUT=validation_logs/pi/$(date +%Y%m%d-%H%M%S)
mkdir -p "$OUT"
RESULTS=$OUT/results.txt
step() { # name command...
    local name=$1; shift
    echo "== $name"
    if "$@" > "$OUT/$name.log" 2>&1; then echo "PASS  $name"; else echo "FAIL  $name (see $OUT/$name.log)"; fi | tee -a "$RESULTS"
    grep -q "^PASS  $name\$" "$RESULTS"
}

{
    echo "model: $model"; uname -srm; grep PRETTY_NAME /etc/os-release
    free -h; df -h .; g++ --version | head -1; cmake --version | head -1; systemctl --version | head -1
    echo "cgroup controllers: $(cat /sys/fs/cgroup/cgroup.controllers)"
    echo "cmdline: $(cat /proc/cmdline)"
    grep -H . /sys/class/thermal/thermal_zone*/type
    vcgencmd get_throttled 2>&1
    echo "--- existing installation"
    command -v arised arise-status || echo "no arised on PATH"
    ls -l /etc/arise 2>&1; systemctl status arised --no-pager 2>&1 | head -5
} | tee "$OUT/platform.txt"

step configure cmake -S . -B build -DARISE_FETCH_GTEST=ON -DCMAKE_BUILD_TYPE=Release || exit 1
step build cmake --build build -j2 || exit 1
step unit-tests ctest --test-dir build --output-on-failure
cat > "$OUT/delegated.sh" <<'EOS'
cg=/sys/fs/cgroup$(sed -n 's/^0:://p' /proc/self/cgroup)
mkdir "$cg/main" && echo $$ > "$cg/main/cgroup.procs" || exit 99
ARISE_CGROUP_TEST_ROOT=$cg exec ctest --test-dir build -R 'CGroup|ResourceArbiter|DelegatedCgroup|Stability' --output-on-failure
EOS
step delegated-cgroup-tests systemd-run --user --scope -q -p Delegate=yes bash "$OUT/delegated.sh"
step lifecycle env SOAK=600 scripts/lifecycle_check.sh build "$OUT/lifecycle"
step thermal python3 scripts/pi/thermal_experiment.py --out "$OUT/thermal"
git checkout -q arise.log 2>/dev/null

echo; cat "$RESULTS"; echo "Send back: $OUT"
! grep -q '^FAIL' "$RESULTS"
