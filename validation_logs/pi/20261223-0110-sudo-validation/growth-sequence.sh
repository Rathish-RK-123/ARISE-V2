export XDG_RUNTIME_DIR=/run/user/1000
cd ~/ARISE-V2; OUT=$(cat validation_logs/pi/.current-run); SRC=$OUT/13-lifecycle-process-rerun
BUILD=$PWD/build; SAMPLE=$PWD/tests/fixtures/timeseries_jena_climate_512x7.csv
stamp() { echo "$(date -Is) $*" >> $OUT/progress.txt; }
for mode in required off; do
  D=$OUT/14-growth-$mode; mkdir -p $D; rm -rf $D/run; mkdir -p $D/run
  stamp "14 growth $mode start"
  ARISE_PLUGIN_DIR=$BUILD ARISE_RESOURCE_ENFORCEMENT=$mode ARISE_RUN_DIR=$D/run ARISE_OBSERVATION_DATA_PATH=$SAMPLE ARISE_DIAGNOSTICS_PATH=$D/run/diagnostics.jsonl \
    systemd-run --user --scope -q -p Delegate=yes $SRC/launch.sh $BUILD/arised $SRC/contract.yaml > $D/arised.log 2>&1 &
  sleep 12; P=$(pgrep -f "^$BUILD/arised" | head -1); kill -USR1 $P
  echo "t_s daemon_rss_kb daemon_anon_kb worker_rss_kb worker_anon_kb worker_cg_mem_kb inferences" > $D/rss.txt
  for i in $(seq 0 40); do
    W=$(pgrep -P $P | head -1)
    d=$(awk '/^VmRSS:/{print $2}' /proc/$P/status); da=$(awk '/^RssAnon:/{print $2}' /proc/$P/status)
    w=$(awk '/^VmRSS:/{print $2}' /proc/$W/status 2>/dev/null); wa=$(awk '/^RssAnon:/{print $2}' /proc/$W/status 2>/dev/null)
    wcg=/sys/fs/cgroup$(sed -n 's/^0:://p' /proc/$W/cgroup 2>/dev/null); wm=$(( $(cat $wcg/memory.current 2>/dev/null || echo 0) / 1024 ))
    echo "$((i*30)) $d $da ${w:-0} ${wa:-0} $wm $(grep -c 'Inference #' $D/arised.log)" >> $D/rss.txt
    sleep 30
  done
  kill -TERM $P; sleep 8; pkill -f "^$BUILD/arised" 2>/dev/null
  stamp "14 growth $mode done"
done
stamp "GROWTH DONE"
