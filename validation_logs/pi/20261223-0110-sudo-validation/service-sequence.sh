export PATH=/home/pi/edge-ai-baseline/tools/cmake-3.31.6-linux-aarch64/bin:$PATH XDG_RUNTIME_DIR=/run/user/1000
cd ~/ARISE-V2; OUT=$(cat validation_logs/pi/.current-run)
stamp() { echo "$(date -Is) $*" >> $OUT/progress.txt; }
stamp "12 reconfigure+build start"
cmake -S . -B build -DCMAKE_INSTALL_PREFIX=/usr > $OUT/12-configure.txt 2>&1; stamp "12 configure exit $?"
cmake --build build -j3 > $OUT/12-build.txt 2>&1; stamp "12 build exit $?"
sudo -A env PATH="$PATH" cmake --install build --prefix /usr > $OUT/12-install.txt 2>&1; stamp "12 install exit $?"
( sudo -A systemd-sysusers; getent passwd arise
  sudo -A install -d -o root -g arise -m 0750 /etc/arise
  sudo -A install -d -o arise -g arise -m 0755 /var/lib/arise/models /var/lib/arise/data /var/log/arise
  sudo -A chown root:arise /etc/arise/arise.env /etc/arise/arise.yaml
  sudo -A chmod 0640 /etc/arise/arise.env /etc/arise/arise.yaml
  sudo -A systemctl daemon-reload; systemctl cat arised.service | head -40 ) > $OUT/12-setup.txt 2>&1; stamp "12 setup exit $?"
( sudo -A systemctl start arised.service; sleep 6; systemctl status arised.service --no-pager | head -15 ) > $OUT/12-service-start.txt 2>&1
( sudo -A systemctl kill -s USR1 arised.service; sleep 25
  PID=$(systemctl show -p MainPID --value arised.service); echo "daemon pid $PID"
  for p in $PID $(pgrep -P $PID); do echo "$p: $(sed -n 's/^0:://p' /proc/$p/cgroup)"; done
  for d in /sys/fs/cgroup/arise.slice/arised.service /sys/fs/cgroup/arise.slice/arised.service/*/; do
    [ -d "$d" ] && echo "$d cpu.max=$(cat $d/cpu.max 2>/dev/null) memory.max=$(cat $d/memory.max 2>/dev/null) controllers=$(cat $d/cgroup.controllers 2>/dev/null)"; done
  sudo -A systemctl kill -s USR2 arised.service; sleep 6; echo "after deactivate: $(systemctl is-active arised.service)" ) > $OUT/12-service-run.txt 2>&1; stamp "12 service run done"
( OLD=$(systemctl show -p MainPID --value arised.service); sudo -A kill -KILL $OLD; sleep 12
  echo "old pid $OLD, new pid $(systemctl show -p MainPID --value arised.service), state $(systemctl is-active arised.service)" ) > $OUT/12-service-crash-restart.txt 2>&1
sudo -A journalctl -u arised.service --no-pager -n 200 > $OUT/12-service-journal.txt 2>&1
# isolated-plugin variant through the service environment file
( echo 'ARISE_PLUGIN_ISOLATION=process' | sudo -A tee -a /etc/arise/arise.env >/dev/null
  sudo -A systemctl restart arised.service; sleep 6
  sudo -A systemctl kill -s USR1 arised.service; sleep 30
  PID=$(systemctl show -p MainPID --value arised.service)
  for p in $PID $(pgrep -P $PID); do echo "$p: $(sed -n 's/^0:://p' /proc/$p/cgroup)  $(tr '\0' ' ' < /proc/$p/cmdline | cut -c1-70)"; done
  W=$(pgrep -f arise-plugin-host | head -1); echo "worker pid $W"; [ -n "$W" ] && sudo -A kill -KILL $W; sleep 25
  echo "worker after kill: $(pgrep -f arise-plugin-host | head -1); daemon: $(systemctl is-active arised.service)"
  sudo -A journalctl -u arised.service --no-pager -n 80
  sudo -A systemctl stop arised.service
  sudo -A sed -i '/^ARISE_PLUGIN_ISOLATION=process$/d' /etc/arise/arise.env
  echo "stopped: $(systemctl is-active arised.service); leftover: $(pgrep -a arise || echo none)" ) > $OUT/12-service-isolated.txt 2>&1; stamp "12 isolated service done"
( ls -l /usr/sbin/arised /usr/lib/aarch64-linux-gnu/arise/plugins | head -16; head -3 /usr/lib/aarch64-linux-gnu/arise/plugins/trusted.sha256; /usr/bin/arise-status --banner 2>&1 | head -40 ) > $OUT/12-installed-layout.txt 2>&1
ctest --test-dir build -R "PluginOutputBridgeTest|InstalledLayout|ProductionPackaging" --output-on-failure > $OUT/12-ctest-installed.txt 2>&1; stamp "12 installed ctest exit $?"
git checkout -q arise.log; stamp "SERVICE PART DONE"
