export PATH=/home/pi/edge-ai-baseline/tools/cmake-3.31.6-linux-aarch64/bin:$PATH XDG_RUNTIME_DIR=/run/user/1000
cd ~/ARISE-V2; OUT=$(cat validation_logs/pi/.current-run)
stamp() { echo "$(date -Is) $*" >> $OUT/progress.txt; }
mainpid() { systemctl show -p MainPID --value arised.service; }
stamp "12r cleanup of wrong install (/usr/etc, /usr/var) start"
sudo -A systemctl stop arised.service
sudo -A xargs -r rm -f < build/install_manifest.txt
sudo -A rmdir -p --ignore-fail-on-non-empty /usr/etc/arise /usr/var/lib/arise/models/timeseries /usr/var/lib/arise/models/nlp /usr/var/lib/arise/models/rl /usr/var/lib/arise/models/anomaly /usr/var/lib/arise/models/sensor_fusion /usr/var/lib/arise/data 2>/dev/null
ls /usr/etc /usr/var 2>&1 | head -3 > $OUT/12r-cleanup-check.txt
cmake -S . -B build -DCMAKE_INSTALL_PREFIX=/usr > $OUT/12r-configure.txt 2>&1; stamp "12r configure exit $?"
cmake --build build -j3 > $OUT/12r-build.txt 2>&1; stamp "12r build exit $?"
sudo -A env PATH="$PATH" cmake --install build --prefix /usr > $OUT/12r-install.txt 2>&1; stamp "12r install exit $?"
grep -c "^-- Installing: /etc/arise" $OUT/12r-install.txt > $OUT/12r-install-etc-check.txt; grep "/etc/arise/arise.yaml\|/var/lib/arise/models/timeseries" $OUT/12r-install.txt >> $OUT/12r-install-etc-check.txt
( sudo -A install -d -o root -g arise -m 0750 /etc/arise
  sudo -A install -d -o arise -g arise -m 0755 /var/lib/arise/models /var/lib/arise/data /var/log/arise
  sudo -A chown root:arise /etc/arise/arise.env /etc/arise/arise.yaml
  sudo -A chmod 0640 /etc/arise/arise.env /etc/arise/arise.yaml
  sudo -A chown -R arise:arise /var/lib/arise
  sudo -A systemctl daemon-reload; ls -l /etc/arise /var/lib/arise/models ) > $OUT/12r-setup.txt 2>&1; stamp "12r setup exit $?"
( sudo -A systemctl reset-failed arised.service; sudo -A systemctl start arised.service; sleep 8; systemctl status arised.service --no-pager | head -14; echo "--- journal"; sudo -A journalctl -u arised.service --no-pager -n 25 ) > $OUT/12r-service-start.txt 2>&1; stamp "12r service started: $(systemctl is-active arised.service)"
if [ "$(systemctl is-active arised.service)" = active ]; then
 ( sudo -A systemctl kill -s USR1 arised.service; sleep 30
   PID=$(mainpid); echo "daemon pid $PID state $(systemctl is-active arised.service)"
   for p in $PID $(pgrep -P $PID); do echo "$p: $(sed -n 's/^0:://p' /proc/$p/cgroup)"; done
   for d in /sys/fs/cgroup/arise.slice/arised.service /sys/fs/cgroup/arise.slice/arised.service/*/; do
     [ -d "$d" ] && echo "$d cpu.max=$(cat $d/cpu.max 2>/dev/null) memory.max=$(cat $d/memory.max 2>/dev/null) controllers=$(cat $d/cgroup.controllers 2>/dev/null)"; done
   sudo -A systemctl kill -s USR2 arised.service; sleep 8; echo "after deactivate: $(systemctl is-active arised.service)" ) > $OUT/12r-service-run.txt 2>&1; stamp "12r service run done"
 ( OLD=$(mainpid); if [ "${OLD:-0}" -gt 1 ]; then sudo -A kill -KILL "$OLD"; sleep 14; echo "old pid $OLD, new pid $(mainpid), state $(systemctl is-active arised.service)"; else echo "no daemon pid; skipped"; fi ) > $OUT/12r-service-crash-restart.txt 2>&1; stamp "12r crash restart done"
 ( echo 'ARISE_PLUGIN_ISOLATION=process' | sudo -A tee -a /etc/arise/arise.env >/dev/null
   sudo -A systemctl restart arised.service; sleep 8
   sudo -A systemctl kill -s USR1 arised.service; sleep 35
   PID=$(mainpid); echo "daemon pid $PID"
   for p in $PID $(pgrep -P $PID); do echo "$p: $(sed -n 's/^0:://p' /proc/$p/cgroup)  $(tr '\0' ' ' < /proc/$p/cmdline | cut -c1-70)"; done
   W=$(pgrep -f arise-plugin-host | head -1); echo "worker pid ${W:-none}"; [ -n "$W" ] && sudo -A kill -KILL "$W"; sleep 30
   echo "worker after kill: $(pgrep -f arise-plugin-host | head -1); daemon: $(systemctl is-active arised.service)"
   sudo -A journalctl -u arised.service --no-pager -n 60 | cut -c1-220 ) > $OUT/12r-service-isolated.txt 2>&1; stamp "12r isolated service done"
fi
sudo -A systemctl stop arised.service
sudo -A sed -i '/^ARISE_PLUGIN_ISOLATION=process$/d' /etc/arise/arise.env
( echo "stopped: $(systemctl is-active arised.service); leftover: $(pgrep -a arise || echo none)"; grep -c ISOLATION /etc/arise/arise.env ) > $OUT/12r-service-stop.txt 2>&1
sudo -A journalctl -u arised.service --no-pager -n 250 > $OUT/12r-service-journal.txt 2>&1
( ls -l /usr/sbin/arised /usr/lib/aarch64-linux-gnu/arise/plugins | head -16; head -3 /usr/lib/aarch64-linux-gnu/arise/plugins/trusted.sha256; /usr/bin/arise-status --banner 2>&1 | head -40 ) > $OUT/12r-installed-layout.txt 2>&1
ctest --test-dir build -R "PluginOutputBridgeTest|InstalledLayout|ProductionPackaging|ONNXEngineTest" --output-on-failure > $OUT/12r-ctest-installed.txt 2>&1; stamp "12r installed ctest exit $?"
git checkout -q arise.log; stamp "SERVICE PART 2 DONE"
