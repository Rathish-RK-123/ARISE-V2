cg=/sys/fs/cgroup$(sed -n 's/^0:://p' /proc/self/cgroup)
mkdir "$cg/main" && echo $$ > "$cg/main/cgroup.procs" || exit 99
ARISE_CGROUP_TEST_ROOT=$cg exec ctest --test-dir build -R 'CGroup|ResourceArbiter|DelegatedCgroup|Stability' --output-on-failure
