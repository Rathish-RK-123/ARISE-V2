#!/bin/sh
# Mimics DelegateSubgroup=main inside a delegated scope.
if [ -z "${NO_SUBGROUP:-}" ]; then
    cg=/sys/fs/cgroup$(sed -n 's/^0:://p' /proc/self/cgroup)
    mkdir "$cg/main" && echo $$ > "$cg/main/cgroup.procs" || exit 99
fi
exec "$@"
