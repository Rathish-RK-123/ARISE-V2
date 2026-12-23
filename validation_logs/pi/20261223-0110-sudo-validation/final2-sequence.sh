export PATH=/home/pi/edge-ai-baseline/tools/cmake-3.31.6-linux-aarch64/bin:$PATH XDG_RUNTIME_DIR=/run/user/1000
cd ~/ARISE-V2; OUT=$(cat validation_logs/pi/.current-run); MODEL=$(grep ^MODEL= $OUT/10-model.txt | cut -d= -f2)
stamp() { echo "$(date -Is) $*" >> $OUT/progress.txt; }
while ! grep -q "GROWTH DONE" $OUT/progress.txt; do sleep 20; done
stamp "15 lifecycle split rerun start"
ENFORCEMENT=required ISOLATION=process CYCLES=40 SOAK=600 scripts/lifecycle_check.sh build $OUT/15-lifecycle-process-split > $OUT/15-lifecycle-process-split.txt 2>&1; stamp "15 lifecycle split exit $?"
ENFORCEMENT=required ISOLATION=process CYCLES=2 SOAK=600 scripts/lifecycle_check.sh build $OUT/15-lifecycle-process-fewcycles > $OUT/15-lifecycle-process-fewcycles.txt 2>&1; stamp "15 lifecycle 2-cycle exit $?"
stamp "15 concurrent enforced start"
ENFORCED=1 scripts/concurrent_workload_check.sh build $MODEL $OUT/15-concurrent-enforced 240 > $OUT/15-concurrent-enforced.txt 2>&1; stamp "15 concurrent enforced exit $?"
git checkout -q arise.log; stamp "FINAL2 DONE"
