#!/usr/bin/env bash
# Run a command inside a systemd-delegated cgroup scope, the way the arised
# service runs (the command lives in a "main" subgroup; the scope root stays
# free for ARISE to create children). No root needed, but the user manager must
# delegate the cpu and memory controllers (see SUDO_VALIDATION_COMMANDS.md, part 3).
#
# usage: scripts/pi/run_delegated.sh COMMAND [ARGS...]
# Exports ARISE_CGROUP_TEST_ROOT (the scope) and ARISE_RESOURCE_ENFORCEMENT=required.
set -u
[ $# -ge 1 ] || { echo "usage: $0 COMMAND [ARGS...]"; exit 2; }
export XDG_RUNTIME_DIR=${XDG_RUNTIME_DIR:-/run/user/$(id -u)}
exec systemd-run --user --scope --quiet -p Delegate=yes -p CPUAccounting=yes -p MemoryAccounting=yes \
    bash -c '
    cg=/sys/fs/cgroup$(sed -n "s/^0:://p" /proc/self/cgroup)
    echo "delegated scope: $cg"
    echo "controllers available: $(cat "$cg/cgroup.controllers")"
    case " $(cat "$cg/cgroup.controllers") " in
        *" cpu "*" memory "*|*" memory "*" cpu "*) ;;
        *) echo "BLOCKED: the scope lacks the cpu and memory controllers"; exit 3 ;;
    esac
    export ARISE_CGROUP_TEST_ROOT=$cg ARISE_RESOURCE_ENFORCEMENT=required
    mkdir "$cg/main" && echo $$ > "$cg/main/cgroup.procs" || { echo "cannot create $cg/main"; exit 99; }
    exec "$@"
    ' run_delegated "$@"
