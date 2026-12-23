export PATH=/home/pi/edge-ai-baseline/tools/cmake-3.31.6-linux-aarch64/bin:$PATH XDG_RUNTIME_DIR=/run/user/1000
cd ~/ARISE-V2; OUT=$(cat validation_logs/pi/.current-run); MODEL=$(grep ^MODEL= $OUT/10-model.txt | cut -d= -f2)
stamp() { echo "$(date -Is) $*" >> $OUT/progress.txt; }
stamp "09a lifecycle process start"
ENFORCEMENT=required ISOLATION=process CYCLES=40 SOAK=600 scripts/lifecycle_check.sh build $OUT/09-lifecycle-process > $OUT/09-lifecycle-process.txt 2>&1; stamp "09a exit $?"
stamp "09b lifecycle inprocess start"
ENFORCEMENT=required CYCLES=40 SOAK=600 scripts/lifecycle_check.sh build $OUT/09-lifecycle-inprocess > $OUT/09-lifecycle-inprocess.txt 2>&1; stamp "09b exit $?"
stamp "10a isolation start"
scripts/pi/run_delegated.sh scripts/isolation_fault_check.sh build $MODEL $OUT/10-isolation > $OUT/10-isolation.txt 2>&1; stamp "10a exit $?"
stamp "10b concurrent start"
scripts/pi/run_delegated.sh scripts/concurrent_workload_check.sh build $MODEL $OUT/10-concurrent 240 > $OUT/10-concurrent.txt 2>&1; stamp "10b exit $?"
stamp "10c soak start"
LOADS=steady scripts/pi/run_delegated.sh scripts/predictive_benchmark.sh build $MODEL $OUT/10-soak 600 > $OUT/10-soak.txt 2>&1; stamp "10c exit $?"
( echo "$(( $(cat /sys/class/thermal/thermal_zone0/temp) / 1000 )) C"; vcgencmd get_throttled ) > $OUT/10-after-soak.txt
stamp "11 full ctest start"
ctest --test-dir build -j2 --output-on-failure > $OUT/11-ctest-full.txt 2>&1; stamp "11 exit $?"
ctest --test-dir build -R TTS --output-on-failure > $OUT/11-ctest-tts.txt 2>&1; stamp "11 tts exit $?"
git checkout -q arise.log
stamp "ALL DONE"
