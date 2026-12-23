export PATH=/home/pi/edge-ard-baseline:$PATH
export PATH=/home/pi/edge-ai-baseline/tools/cmake-3.31.6-linux-aarch64/bin:$PATH XDG_RUNTIME_DIR=/run/user/1000
cd ~/ARISE-V2; OUT=$(cat validation_logs/pi/.current-run)
stamp() { echo "$(date -Is) $*" >> $OUT/progress.txt; }
ctest --test-dir build -R "InstalledLayout|PluginOutputBridgeTest" --output-on-failure > $OUT/13-ctest-installed-layout.txt 2>&1; stamp "13 installed layout ctest exit $?"
[ -z "$(find /usr/var -type f 2>/dev/null)" ] && sudo -A rm -rf /usr/var
( sudo -A systemctl start arised.service; sleep 6
  sudo -A systemctl kill -s USR1 arised.service; sleep 30
  PID=$(systemctl show -p MainPID --value arised.service); echo "daemon $PID in $(sed -n 's/^0:://p' /proc/$PID/cgroup)"
  for d in /sys/fs/cgroup/arise.slice/arised.service/*/ /sys/fs/cgroup/arise.slice/arised.service/*/*/; do
    [ -d "$d" ] && echo "$d cpu.max=$(cat $d/cpu.max 2>/dev/null) memory.max=$(cat $d/memory.max 2>/dev/null) procs=$(cat $d/cgroup.procs 2>/dev/null | tr '\n' ' ')"; done
  sudo -A systemctl stop arised.service; echo "stopped: $(systemctl is-active arised.service)" ) > $OUT/13-service-leaf-limits.txt 2>&1; stamp "13 leaf limits done"
ENFORCEMENT=required ISOLATION=process CYCLES=40 SOAK=600 scripts/lifecycle_check.sh build $OUT/13-lifecycle-process-rerun > $OUT/13-lifecycle-process-rerun.txt 2>&1; stamp "13 lifecycle rerun exit $?"
git checkout -q arise.log; stamp "FINAL SEQUENCE DONE"
