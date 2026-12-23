# ARISE on Raspberry Pi 4: step-by-step test commands

Run these on the **Raspberry Pi terminal**, in order, one step at a time.
Every result is saved on the Pi in one folder: `~/ARISE-V2/validation_logs/pi/` (a new sub-folder per run).
Nothing here pushes to GitHub or deletes old logs.

Steps marked **(sudo)** change the system. They are safe to run, but they are the ones that need your approval.
If any step does not match its "Expected" line, **stop and send me that step's output**. Do not continue.

---

## 1. Prepare the terminal and the results folder

Run this at the start of every new terminal (and again after the reboot in step 7):

```bash
export PATH="/home/pi/edge-ai-baseline/tools/cmake-3.31.6-linux-aarch64/bin:$PATH"
export XDG_RUNTIME_DIR=/run/user/$(id -u)
cd ~/ARISE-V2
mkdir -p validation_logs/pi
```

Create the results folder for this run (do this **once**, not again after the reboot):

```bash
export OUT=~/ARISE-V2/validation_logs/pi/$(date +%Y%m%d-%H%M)-sudo-validation
mkdir -p $OUT
echo $OUT > ~/ARISE-V2/validation_logs/pi/.current-run
echo "Results will be saved in: $OUT"
```

After the reboot, or in any new terminal, load the same folder again with:

```bash
export OUT=$(cat ~/ARISE-V2/validation_logs/pi/.current-run)
echo $OUT
```

Expected: a path ending in `-sudo-validation`.

---

## 2. Check the hardware (saved)

```bash
uname -m
cat /etc/os-release
free -h
df -h /
cat /proc/cmdline
cat /sys/fs/cgroup/cgroup.controllers
vcgencmd get_throttled
echo "$(( $(cat /sys/class/thermal/thermal_zone0/temp) / 1000 )) C"
```

Save the same information:

```bash
( uname -a; cat /etc/os-release; free -h; df -h /; cat /proc/cmdline; \
  cat /sys/fs/cgroup/cgroup.controllers; vcgencmd get_throttled; \
  echo "$(( $(cat /sys/class/thermal/thermal_zone0/temp) / 1000 )) C" ) 2>&1 | tee $OUT/02-hardware-before.txt
```

Expected: architecture `aarch64`. The controllers line shows `cpuset cpu io pids` (no `memory` yet).

---

## 3. Get the latest code

The Pi's history is older than GitHub's (the history was cleaned), so a plain `git pull` will refuse.
This keeps a safety branch first, then moves to GitHub's version:

```bash
cd ~/ARISE-V2
git checkout -q arise.log
git status --short
```

Expected: nothing printed (a clean tree). If files are listed, stop and send them to me.

```bash
git branch -f backup/pi-before-sync
git fetch https://github.com/Rathish-RK-123/ARISE-V2.git main
git reset --hard FETCH_HEAD
git log -1 --oneline
```

Expected: the last commit is the newest one you pushed from the laptop (`Add step-by-step sudo validation commands...` or newer). **Push from the laptop first** (`git push origin main`); otherwise the Pi will not get `scripts/pi/run_delegated.sh` and steps 8 to 12 will fail.

---

## 4. Rebuild ARISE

CMake is already configured. Use three parallel jobs, and do not interrupt the build:

```bash
cd ~/ARISE-V2
cmake --build build -j3 2>&1 | tee $OUT/04-build.log | tail -5
```

Expected: the last lines say `Built target ...` and there are no `error` lines. Check:

```bash
grep -c " error " $OUT/04-build.log
```

Expected: `0`.

---

## 5. Install the extra packages (sudo)

`espeak-ng` is needed by 6 text-to-speech tests. `tmux` keeps long tests running if your connection drops.

```bash
sudo apt update
sudo apt install -y espeak-ng tmux
espeak-ng --version
tmux -V
```

Tip: for the long steps (9, 10, 12), start tmux first:

```bash
tmux new -s arise
```

After it opens, run the step 1 commands again inside it, plus `export OUT=$(cat ~/ARISE-V2/validation_logs/pi/.current-run)`.
To come back later: `tmux attach -t arise`.

---

## 6. Turn on the memory cgroup (sudo, then reboot)

**What this does:** the Pi currently disables the memory controller at boot, so memory and CPU limits cannot be tested.
This changes one word in the boot file. **Risk:** a bad edit can stop the Pi from booting, so a backup is made first.

Look at the file and make the backup:

```bash
cat /boot/firmware/cmdline.txt
wc -l /boot/firmware/cmdline.txt
sudo cp -a /boot/firmware/cmdline.txt /boot/firmware/cmdline.txt.bak-before-memcg
ls -l /boot/firmware/cmdline.txt.bak-before-memcg
```

Expected: the file is one line, it contains `cgroup_disable=memory`, and the backup file exists.

Change the one word:

```bash
sudo sed -i 's/\bcgroup_disable=memory\b/cgroup_enable=memory/' /boot/firmware/cmdline.txt
cat /boot/firmware/cmdline.txt
wc -l /boot/firmware/cmdline.txt
```

Expected: still one line, and `cgroup_disable=memory` is now `cgroup_enable=memory`. Everything else is unchanged.

Save a record, then reboot:

```bash
( echo "--- backup:"; cat /boot/firmware/cmdline.txt.bak-before-memcg; echo "--- new:"; cat /boot/firmware/cmdline.txt ) | tee $OUT/06-cmdline-change.txt
sudo reboot
```

If the new line looks wrong, **do not reboot**. Restore the backup instead:

```bash
sudo cp -a /boot/firmware/cmdline.txt.bak-before-memcg /boot/firmware/cmdline.txt
```

---

## 7. After the reboot: check the memory controller

Wait about a minute, reconnect to the Pi, then run the step 1 environment commands (without creating a new results folder) and:

```bash
export OUT=$(cat ~/ARISE-V2/validation_logs/pi/.current-run)
cat /proc/cmdline
cat /sys/fs/cgroup/cgroup.controllers
cat /sys/fs/cgroup/user.slice/user-$(id -u).slice/user@$(id -u).service/cgroup.controllers
```

Save it:

```bash
( cat /proc/cmdline; cat /sys/fs/cgroup/cgroup.controllers; \
  cat /sys/fs/cgroup/user.slice/user-$(id -u).slice/user@$(id -u).service/cgroup.controllers ) 2>&1 | tee $OUT/07-after-reboot.txt
```

Expected: `memory` appears in **both** controller lines (the second line is your login session's).

If `memory` is in the first line but **not** the second, run this once (sudo), then reboot again and repeat step 7:

```bash
sudo mkdir -p /etc/systemd/system/user@.service.d
printf '[Service]\nDelegate=cpu cpuset io memory pids\n' | sudo tee /etc/systemd/system/user@.service.d/arise-delegate.conf
sudo systemctl daemon-reload
sudo reboot
```

If `memory` is missing from the **first** line, stop and send me `07-after-reboot.txt`.

---

## 8. Test the kernel resource limits

```bash
cd ~/ARISE-V2
scripts/pi/run_delegated.sh ctest --test-dir build \
    -R "CGroupManager|ResourceArbiter|StabilityRegression|IntegrationRuntimeLoop|Arbiter" \
    --output-on-failure 2>&1 | tee $OUT/08-cgroup-tests.txt | tail -25
```

Expected: `100% tests passed`. (Before the memory controller existed, 15 passed, 2 failed and 3 were skipped.)
If it prints `BLOCKED`, the controllers are not delegated: go back to step 7.

---

## 9. Test the daemon lifecycle with limits enforced (about 25 minutes each)

Start with the plugin in its own worker process, then the in-process version. Use tmux (step 5).

```bash
cd ~/ARISE-V2
ENFORCEMENT=required ISOLATION=process CYCLES=40 SOAK=600 \
    scripts/lifecycle_check.sh build $OUT/09-lifecycle-process 2>&1 | tee $OUT/09-lifecycle-process.txt | tail -30
```

```bash
ENFORCEMENT=required CYCLES=40 SOAK=600 \
    scripts/lifecycle_check.sh build $OUT/09-lifecycle-inprocess 2>&1 | tee $OUT/09-lifecycle-inprocess.txt | tail -30
```

Expected: lines starting with `PASS`, and none starting with `FAIL`. Check:

```bash
grep -c "^FAIL" $OUT/09-lifecycle-process.txt $OUT/09-lifecycle-inprocess.txt
```

Expected: `0` for both files.

---

## 10. Test a real language model (TinyLlama) with limits enforced

Find the model file:

```bash
MODEL=$(find ~ -name 'tinyllama*.gguf' -not -path '*/validation_logs/*' 2>/dev/null | head -1)
echo $MODEL
```

Expected: a path to a `.gguf` file. If it prints nothing, stop and tell me (do not download anything).

Crash, freeze and shutdown tests of the worker:

```bash
cd ~/ARISE-V2
scripts/pi/run_delegated.sh scripts/isolation_fault_check.sh build $MODEL $OUT/10-isolation 2>&1 | tee $OUT/10-isolation.txt | tail -25
```

Two daemons at once, one worker killed:

```bash
scripts/pi/run_delegated.sh scripts/concurrent_workload_check.sh build $MODEL $OUT/10-concurrent 240 2>&1 | tee $OUT/10-concurrent.txt | tail -25
```

A 10-minute run with the board cooled first, then the temperature afterwards:

```bash
LOADS="steady" scripts/pi/run_delegated.sh scripts/predictive_benchmark.sh build $MODEL $OUT/10-soak 600 2>&1 | tee $OUT/10-soak.txt | tail -25
( echo "$(( $(cat /sys/class/thermal/thermal_zone0/temp) / 1000 )) C"; vcgencmd get_throttled ) | tee $OUT/10-after-soak.txt
```

Expected: the first two end with all checks passing. These have never run with limits on, so a failure is useful information: keep the output.

---

## 11. Run the full test suite

```bash
cd ~/ARISE-V2
ctest --test-dir build -j2 --output-on-failure 2>&1 | tee $OUT/11-ctest-full.txt | tail -30
ctest --test-dir build -R "TTS" --output-on-failure 2>&1 | tee $OUT/11-ctest-tts.txt | tail -15
git checkout -q arise.log
```

Expected: about 288 tests. Last time 269 passed, 13 failed (all missing files or packages) and 6 were skipped. The TTS tests should now pass because `espeak-ng` is installed. Four tests that need `heavy.onnx` and `tiny_add.onnx` will still fail: those files are not in the repository.

---

## 12. Install and test the real ARISE service (sudo)

Install ARISE into the system (this writes under `/usr`, `/etc/arise` and `/var/lib/arise`):

```bash
cd ~/ARISE-V2
cmake -S . -B build -DCMAKE_INSTALL_PREFIX=/usr
cmake --build build -j3
sudo env PATH="$PATH" cmake --install build --prefix /usr 2>&1 | tee $OUT/12-install.txt | tail -10
```

Create the service account and folders, then tell systemd:

```bash
sudo systemd-sysusers
getent passwd arise
sudo install -d -o root -g arise -m 0750 /etc/arise
sudo install -d -o arise -g arise -m 0755 /var/lib/arise/models /var/lib/arise/data /var/log/arise
sudo chown root:arise /etc/arise/arise.env /etc/arise/arise.yaml
sudo chmod 0640 /etc/arise/arise.env /etc/arise/arise.yaml
sudo systemctl daemon-reload
```

Expected: `getent` prints a line for the `arise` user.

Start it and check it is waiting (ARMED):

```bash
sudo systemctl start arised.service
sleep 5
systemctl status arised.service --no-pager | head -15
```

Expected: `Active: active (running)`.

Activate the workload, look at its limits, then deactivate (this saves everything):

```bash
( sudo systemctl kill -s USR1 arised.service; sleep 20
  PID=$(systemctl show -p MainPID --value arised.service); echo "daemon pid $PID"
  for p in $PID $(pgrep -P $PID); do echo "$p: $(sed -n 's/^0:://p' /proc/$p/cgroup)"; done
  for d in /sys/fs/cgroup/arise.slice/arised.service /sys/fs/cgroup/arise.slice/arised.service/*/; do
    [ -d "$d" ] && echo "$d cpu.max=$(cat $d/cpu.max 2>/dev/null) memory.max=$(cat $d/memory.max 2>/dev/null)"; done
  sudo systemctl kill -s USR2 arised.service; sleep 5
  systemctl is-active arised.service ) 2>&1 | tee $OUT/12-service-run.txt
```

Expected: the service stays `active` and no error lines appear in the output.

Kill the daemon on purpose: systemd should restart it by itself after about 5 seconds:

```bash
( OLD=$(systemctl show -p MainPID --value arised.service); sudo kill -KILL $OLD; sleep 10
  echo "old pid $OLD, new pid $(systemctl show -p MainPID --value arised.service), state $(systemctl is-active arised.service)" ) 2>&1 | tee $OUT/12-service-crash-restart.txt
```

Expected: a different new pid and state `active`.

Save the service log, then stop it:

```bash
sudo journalctl -u arised.service --no-pager -n 150 > $OUT/12-service-journal.txt
sudo systemctl stop arised.service
systemctl is-active arised.service
pgrep -a arise || echo "no leftover arise processes"
```

Expected: `inactive` and `no leftover arise processes`.

---

## 13. Undo the installation (sudo; only when you are finished)

```bash
sudo systemctl stop arised.service 2>/dev/null
sudo xargs -r rm -f < ~/ARISE-V2/build/install_manifest.txt
sudo rm -f /etc/systemd/system/user@.service.d/arise-delegate.conf
sudo systemctl daemon-reload
```

This removes only the files the install created. `/etc/arise`, `/var/lib/arise` and the `arise` user stay so you can inspect them.

To turn the memory cgroup change back off (needs a reboot):

```bash
sudo cp -a /boot/firmware/cmdline.txt.bak-before-memcg /boot/firmware/cmdline.txt
sudo reboot
```

---

## 14. Save the summary

```bash
cd ~/ARISE-V2
( echo "run folder: $OUT"; date -Is; git log -1 --oneline
  echo "files saved: $(find $OUT -type f | wc -l)"; du -sh $OUT
  echo "FAIL lines per file:"; grep -c "^FAIL" $OUT/*.txt | grep -v ":0$" || echo "none"
  echo "temperature: $(( $(cat /sys/class/thermal/thermal_zone0/temp) / 1000 )) C"; vcgencmd get_throttled ) 2>&1 | tee $OUT/14-summary.txt
( cd $OUT && find . -type f ! -name SHA256SUMS -exec sha256sum {} + > SHA256SUMS )
git checkout -q arise.log
ls $OUT
```

Everything is now stored in `$OUT` on the Pi.

Copy the results to your laptop. **Run this on the laptop** (replace `<pi-address>` with the Pi's address):

```bash
rsync -a pi@<pi-address>:~/ARISE-V2/validation_logs/pi/ ~/Documents/ARISE-V2/validation_logs/pi/
```

Then tell me the folder name shown by step 1. I will update the status report and README from the real results.
