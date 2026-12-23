# ARISE on Raspberry Pi 4: validation that needs `sudo`

Copy and paste these blocks **on the Raspberry Pi**, in order, one block at a time.
Every block writes its output to one results folder on the Pi:

    ~/ARISE-V2/validation_logs/pi/<date>-sudo-validation/

Nothing here pushes to GitHub or deletes existing logs. Each run gets its own folder.

What needs `sudo` and why (everything else runs as the normal user):

| Part | `sudo` action | Why | Risk |
|---|---|---|---|
| 1 | `apt install espeak-ng tmux` | 6 TTS tests need eSpeak NG; tmux keeps long runs alive over SSH | Adds two packages |
| 2 | Edit `/boot/firmware/cmdline.txt`, then reboot | The memory cgroup controller is disabled (`cgroup_disable=memory`); CPU/memory limits cannot be validated without it | A malformed `cmdline.txt` can stop the Pi booting. A backup is made first; restore it by mounting the SD card on another computer |
| 3b | A systemd drop-in under `/etc/systemd/system/user@.service.d/` (only if needed) | Lets your user session delegate the memory controller | Small, reversible (part 9) |
| 8 | `cmake --install --prefix /usr`, create the `arise` user, install and start `arised.service` | Validates the real installed service | Writes under `/usr`, `/etc/arise`, `/var/lib/arise`; reversible (part 9) |

Stop and report back if any block prints `BLOCKED` or a command fails. Do not keep going past a failure:
later parts assume earlier ones passed.

---

## Part 0. Environment, results folder, baseline (no sudo)

Paste this **first in every new shell** (it also works after the reboot):

```bash
export PATH=/home/pi/edge-ai-baseline/tools/cmake-3.31.6-linux-aarch64/bin:$PATH
export XDG_RUNTIME_DIR=/run/user/$(id -u)
cd ~/ARISE-V2 || exit 1
mkdir -p validation_logs/pi
if [ ! -f validation_logs/pi/.current-sudo-run ]; then
  echo "$HOME/ARISE-V2/validation_logs/pi/$(date +%Y%m%d-%H%M)-sudo-validation" > validation_logs/pi/.current-sudo-run
fi
export OUT=$(cat validation_logs/pi/.current-sudo-run)
mkdir -p "$OUT"
echo "Results folder: $OUT"
```

Baseline snapshot (before any change):

```bash
{
  echo "== date";            date -Is
  echo "== model";           tr -d '\0' < /proc/device-tree/model; echo
  echo "== kernel/os";       uname -a; grep PRETTY_NAME /etc/os-release
  echo "== cmdline";         cat /proc/cmdline
  echo "== cgroup controllers (root)"; cat /sys/fs/cgroup/cgroup.controllers
  echo "== user manager delegated controllers"; cat /sys/fs/cgroup/user.slice/user-$(id -u).slice/user@$(id -u).service/cgroup.controllers
  echo "== memory/disk/swap"; free -h; df -h /; cat /proc/swaps
  echo "== temperature/throttle"; echo "$(( $(cat /sys/class/thermal/thermal_zone0/temp) / 1000 )) C"; vcgencmd get_throttled
  echo "== toolchain";        g++ --version | head -1; cmake --version | head -1; systemctl --version | head -1
  echo "== git";              git rev-parse HEAD; git status --short | head
} 2>&1 | tee "$OUT/part0-baseline.txt"
```

### 0b. Bring the Pi source up to the latest GitHub commit (optional but recommended)

The Pi still has the pre-rewrite history; the files are the same except for a one-line banner fix and the
validation logs. This keeps a backup branch and refuses to run if you have uncommitted work.

```bash
{
  git checkout -q arise.log 2>/dev/null
  if [ -n "$(git status --short --untracked-files=no)" ]; then echo "BLOCKED: uncommitted changes, not touching the tree"; git status --short; else
    git branch -f backup/pi-before-sync "$(git rev-parse HEAD)"
    git fetch https://github.com/Rathish-RK-123/ARISE-V2.git main && git reset --hard FETCH_HEAD
    git log --oneline -3
  fi
} 2>&1 | tee "$OUT/part0b-sync-source.txt"
```

### 0c. Rebuild what changed (about 5 to 20 minutes; do it inside tmux if you can, see part 1)

```bash
cmake --build build -j3 2>&1 | tee "$OUT/part0c-build.log" | tail -5
echo "BUILD EXIT: ${PIPESTATUS[0]}" | tee -a "$OUT/part0c-build.log"
```

Expect `BUILD EXIT: 0`. A full `-j3` rebuild of every target can take much longer than the earlier targeted build.

---

## Part 1. Install packages (sudo)

```bash
{
  sudo apt update
  sudo apt install -y espeak-ng tmux
  espeak-ng --version
  tmux -V
} 2>&1 | tee "$OUT/part1-packages.txt"
```

Run the long parts (5, 6, 8) inside tmux so an SSH drop does not kill them:

```bash
tmux new -s arise     # reattach later with:  tmux attach -t arise
```

(After starting tmux, run the Part 0 environment block again inside it.)

---

## Part 2. Enable the memory cgroup controller (sudo, then reboot)

Check the current line, make a backup, change one option, verify, then reboot.

```bash
{
  echo "== before"; cat /boot/firmware/cmdline.txt; wc -l /boot/firmware/cmdline.txt
  grep -q 'cgroup_disable=memory' /boot/firmware/cmdline.txt || echo "NOTE: cgroup_disable=memory not present; stop and report"
  sudo cp -a /boot/firmware/cmdline.txt /boot/firmware/cmdline.txt.bak-before-memcg
  sudo sed -i 's/\bcgroup_disable=memory\b/cgroup_enable=memory/' /boot/firmware/cmdline.txt
  echo "== after";  cat /boot/firmware/cmdline.txt; wc -l /boot/firmware/cmdline.txt
  echo "== backup"; ls -l /boot/firmware/cmdline.txt.bak-before-memcg
} 2>&1 | tee "$OUT/part2-cmdline-change.txt"
```

Check: the `after` text must be **one line** (`wc -l` prints 1), identical to `before` except
`cgroup_disable=memory` became `cgroup_enable=memory`. If it is wrong, restore it before rebooting:

```bash
# ONLY if the change above looks wrong:
sudo cp -a /boot/firmware/cmdline.txt.bak-before-memcg /boot/firmware/cmdline.txt
```

Reboot (your SSH session will drop; reconnect after about a minute):

```bash
sudo reboot
```

---

## Part 3. After the reboot: confirm the memory controller exists (no sudo)

Paste the Part 0 environment block again, then:

```bash
{
  echo "== cmdline";  cat /proc/cmdline
  echo "== root controllers"; cat /sys/fs/cgroup/cgroup.controllers
  echo "== user manager delegated controllers"; cat /sys/fs/cgroup/user.slice/user-$(id -u).slice/user@$(id -u).service/cgroup.controllers
  echo "== uptime/throttle"; uptime; vcgencmd get_throttled
} 2>&1 | tee "$OUT/part3-after-reboot.txt"
```

Required: `memory` appears in the root controllers. If it does not, stop and report this file.

If `memory` is in the root list but **not** in the user-manager list, do part 3b. Otherwise skip to part 4.

### 3b. Delegate the memory controller to your user session (sudo; only if needed)

```bash
{
  sudo mkdir -p /etc/systemd/system/user@.service.d
  printf '[Service]\nDelegate=cpu cpuset io memory pids\n' | sudo tee /etc/systemd/system/user@.service.d/arise-delegate.conf
  sudo systemctl daemon-reload
  echo "Now reboot or log out all sessions, log in again, then repeat part 3."
} 2>&1 | tee "$OUT/part3b-delegate-dropin.txt"
sudo reboot
```

---

## Part 4. Kernel-enforcement tests (no sudo)

Real cgroup limits: the delegated cgroup test subset, with the memory controller present.

```bash
scripts/pi/run_delegated.sh ctest --test-dir build -R "CGroupManager|ResourceArbiter|StabilityRegression|IntegrationRuntimeLoop|Arbiter" \
    --output-on-failure 2>&1 | tee "$OUT/part4-cgroup-ctest.txt" | tail -25
```

Expected: no `Failed` and no skip caused by "lacks required cpu and memory controllers". Before this, 15 passed,
2 failed and 3 skipped because the memory controller was absent.

---

## Part 5. Daemon lifecycle with enforcement REQUIRED (no sudo; use tmux, about 25 minutes each)

Process-isolated plugin (worker in its own cgroup) then in-process plugin:

```bash
ENFORCEMENT=required ISOLATION=process CYCLES=40 SOAK=600 scripts/lifecycle_check.sh build "$OUT/lifecycle-required-process" \
    2>&1 | tee "$OUT/part5-lifecycle-required-process.txt" | tail -40
ENFORCEMENT=required CYCLES=40 SOAK=600 scripts/lifecycle_check.sh build "$OUT/lifecycle-required-inprocess" \
    2>&1 | tee "$OUT/part5-lifecycle-required-inprocess.txt" | tail -40
```

Expected in process mode: `worker cgroup` check passes (worker is the only tenant of its cgroup), a `cpu.max`
quota is read back, and no `FAIL` lines. Keep any `FAIL` output, do not edit it.

---

## Part 6. TinyLlama under real enforcement (no sudo; use tmux, about 30 minutes)

Find the model first (it was used in the earlier Pi runs):

```bash
MODEL=$(find ~ -name 'tinyllama*.gguf' -not -path '*/validation_logs/*' 2>/dev/null | head -1)
echo "MODEL=$MODEL"; ls -l "$MODEL" | tee "$OUT/part6-model.txt"
```

If `MODEL` is empty, stop and report; do not download anything without asking.

Fault containment with kernel limits on (kill, hang, shutdown with a frozen worker):

```bash
scripts/pi/run_delegated.sh scripts/isolation_fault_check.sh build "$MODEL" "$OUT/tinyllama-isolation-enforced" \
    2>&1 | tee "$OUT/part6-isolation-enforced.txt" | tail -30
```

Two daemons, one worker killed:

```bash
scripts/pi/run_delegated.sh scripts/concurrent_workload_check.sh build "$MODEL" "$OUT/tinyllama-concurrent-enforced" 240 \
    2>&1 | tee "$OUT/part6-concurrent-enforced.txt" | tail -30
```

Cooled thermal/CPU behaviour with a long soak (10 minutes per run, one load shape; the script cools the board between runs):

```bash
LOADS="steady" scripts/pi/run_delegated.sh scripts/predictive_benchmark.sh build "$MODEL" "$OUT/tinyllama-soak-enforced" 600 \
    2>&1 | tee "$OUT/part6-soak-enforced.txt" | tail -30
{ echo "temp $(( $(cat /sys/class/thermal/thermal_zone0/temp) / 1000 )) C"; vcgencmd get_throttled; } | tee "$OUT/part6-after-soak-thermal.txt"
```

These scripts have not been run under enforcement before. If one fails, that failure is a result: keep the output.

---

## Part 7. Full test suite and the TTS tests (eSpeak installed in part 1)

```bash
ctest --test-dir build -j2 --output-on-failure 2>&1 | tee "$OUT/part7-ctest-full.txt" | tail -40
ctest --test-dir build -R "TTS" --output-on-failure 2>&1 | tee "$OUT/part7-ctest-tts.txt" | tail -20
git checkout -q arise.log      # tests modify this tracked file; restore it
```

Previous result on the Pi: 288 tests, 269 passed, 13 failed, 6 skipped. The 4 tests that need missing ONNX fixtures
(`heavy.onnx`, `tiny_add.onnx`) will still fail; those files are not in the repository.

---

## Part 8. Install and run the real systemd service (sudo)

Reconfigure for a `/usr` install so the service file, `/etc/arise` and `/var/lib/arise` agree, build, and install:

```bash
{
  cmake -S . -B build -DCMAKE_INSTALL_PREFIX=/usr
  cmake --build build -j3
  sudo env PATH="$PATH" cmake --install build --prefix /usr
  ls -l /usr/sbin/arised /usr/lib/systemd/system/arised.service /etc/arise /var/lib/arise/models
} 2>&1 | tee "$OUT/part8-install.txt" | tail -40
```

Create the service account and directories (the same steps as `systemd/postinst`), then reload systemd:

```bash
{
  sudo systemd-sysusers
  getent passwd arise
  sudo install -d -o root -g arise -m 0750 /etc/arise
  sudo install -d -o arise -g arise -m 0755 /var/lib/arise/models /var/lib/arise/data /var/log/arise
  sudo chown root:arise /etc/arise/arise.env /etc/arise/arise.yaml
  sudo chmod 0640 /etc/arise/arise.env /etc/arise/arise.yaml
  sudo systemctl daemon-reload
  systemctl cat arised.service | head -40
} 2>&1 | tee "$OUT/part8-setup.txt"
```

Start, check it ARMED, activate, check limits, deactivate, stop. Everything is saved:

```bash
{
  sudo systemctl start arised.service; sleep 5
  systemctl status arised.service --no-pager | head -15
  echo "== ARMED, then activate"; sudo systemctl kill -s USR1 arised.service; sleep 20
  PID=$(systemctl show -p MainPID --value arised.service); echo "daemon pid $PID"
  echo "== cgroups of daemon and any worker"
  for p in $PID $(pgrep -P $PID) ; do echo "$p: $(sed -n 's/^0:://p' /proc/$p/cgroup)  $(tr '\0' ' ' < /proc/$p/cmdline | cut -c1-60)"; done
  CG=/sys/fs/cgroup/arise.slice/arised.service
  for d in $CG $CG/main $CG/*/ ; do [ -d "$d" ] && echo "$d: cpu.max=$(cat $d/cpu.max 2>/dev/null) memory.max=$(cat $d/memory.max 2>/dev/null)"; done
  echo "== deactivate"; sudo systemctl kill -s USR2 arised.service; sleep 5
  systemctl status arised.service --no-pager | head -8
  echo "== restart survives"; sudo systemctl restart arised.service; sleep 5; systemctl is-active arised.service
  echo "== stop is clean"; sudo systemctl stop arised.service; systemctl is-active arised.service
  echo "== journal"; sudo journalctl -u arised.service --no-pager -n 120
  echo "== leftover arise processes"; pgrep -a arise || echo none
} 2>&1 | tee "$OUT/part8-service-run.txt" | tail -60
```

Crash recovery under systemd (kills the daemon with SIGKILL; `Restart=on-failure` should bring it back after 5 s):

```bash
{
  sudo systemctl start arised.service; sleep 5
  OLD=$(systemctl show -p MainPID --value arised.service); sudo kill -KILL "$OLD"; sleep 10
  NEW=$(systemctl show -p MainPID --value arised.service)
  echo "old pid $OLD new pid $NEW state $(systemctl is-active arised.service)"
  sudo systemctl stop arised.service
} 2>&1 | tee "$OUT/part8-service-crash-restart.txt"
```

Isolated-plugin service run (sets `plugin_isolation: process` for the service through `arise.env`, then removes it):

```bash
{
  echo 'ARISE_PLUGIN_ISOLATION=process' | sudo tee -a /etc/arise/arise.env
  sudo systemctl restart arised.service; sleep 5
  sudo systemctl kill -s USR1 arised.service; sleep 20
  PID=$(systemctl show -p MainPID --value arised.service)
  for p in $PID $(pgrep -P $PID); do echo "$p: $(sed -n 's/^0:://p' /proc/$p/cgroup)  $(tr '\0' ' ' < /proc/$p/cmdline | cut -c1-60)"; done
  W=$(pgrep -f arise-plugin-host | head -1); [ -n "$W" ] && sudo kill -KILL "$W"; sleep 20
  echo "worker after kill: $(pgrep -f arise-plugin-host | head -1)  daemon alive: $(systemctl is-active arised.service)"
  sudo systemctl stop arised.service
  sudo sed -i '/^ARISE_PLUGIN_ISOLATION=process$/d' /etc/arise/arise.env
  sudo journalctl -u arised.service --no-pager -n 80
} 2>&1 | tee "$OUT/part8-service-isolated.txt" | tail -40
```

The installed-layout tests (the installed binary, plugins and trust list):

```bash
{ ls -l /usr/lib/aarch64-linux-gnu/arise/plugins | head -20; cat /usr/lib/aarch64-linux-gnu/arise/plugins/trusted.sha256 | head -3
  /usr/bin/arise-status --banner 2>&1 | head -45; } 2>&1 | tee "$OUT/part8-installed-layout.txt"
```

---

## Part 9. Undo everything (sudo; run when finished, or if you want a clean Pi)

Service removal and the optional delegation drop-in:

```bash
{
  sudo systemctl stop arised.service 2>/dev/null; sudo systemctl disable arised.service 2>/dev/null
  sudo rm -f /usr/lib/systemd/system/arised.service /usr/lib/systemd/system/arise.slice /usr/lib/sysusers.d/arise.conf
  sudo xargs -r rm -f < build/install_manifest.txt     # removes only files this install created
  sudo rm -f /etc/systemd/system/user@.service.d/arise-delegate.conf
  sudo systemctl daemon-reload
} 2>&1 | tee "$OUT/part9-uninstall.txt"
```

(`/etc/arise`, `/var/lib/arise` and the `arise` user are kept so you can inspect them; remove them yourself if you
want: `sudo rm -rf /etc/arise /var/lib/arise /var/log/arise; sudo userdel arise`.)

Revert the memory controller change (only if you want it off again; needs a reboot):

```bash
sudo cp -a /boot/firmware/cmdline.txt.bak-before-memcg /boot/firmware/cmdline.txt && sudo reboot
```

---

## Part 10. Finish: summary and integrity record (no sudo)

```bash
{
  echo "run folder: $OUT"; date -Is; git rev-parse HEAD
  echo "== files"; find "$OUT" -type f | wc -l; du -sh "$OUT"
  echo "== FAIL lines per result file"; grep -c "^FAIL" "$OUT"/*.txt 2>/dev/null | grep -v ":0$" || echo "no FAIL lines"
  echo "== final thermal"; echo "$(( $(cat /sys/class/thermal/thermal_zone0/temp) / 1000 )) C"; vcgencmd get_throttled
} 2>&1 | tee "$OUT/part10-summary.txt"
( cd "$OUT" && find . -type f ! -name SHA256SUMS -exec sha256sum {} + > SHA256SUMS ) && echo "checksums written"
git checkout -q arise.log; git status --short | head
```

Bring the results back to the laptop (run this **on the laptop**, not the Pi; replace `<pi-address>`):

```bash
rsync -a pi@<pi-address>:~/ARISE-V2/validation_logs/pi/ ~/Documents/ARISE-V2/validation_logs/pi/
```

Then send me the folder name from `part10-summary.txt`; I will update `ARISE_STATUS_REPORT.md` and the README from the real output.
