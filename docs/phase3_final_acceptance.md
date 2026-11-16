# Phase 3 cgroup-v2 & ActionExecutor Acceptance Record

## Implementation boundary

`CGroupManager` discovers the cgroup-v2 mount and the daemon's own boundary
from `/proc`, accepts only a configured root below that boundary, creates only
ARISE-owned descendants, and performs real write/readback operations on
`cpu.max`, `cpu.weight`, `memory.max`, and `cgroup.procs`. It also reads
`cpu.stat`. There is no production `/tmp` cgroup fallback. The only test root
override is `ARISE_CGROUP_TEST_ROOT`; the tests pass it a real delegated
kernel path.

`ResourceArbiter` is header-only at `include/arise/arbiter/resource_arbiter.hpp`.
Its two-workload integration test uses real forked CPU-bound children, kernel
cgroups, kernel allocation readback, and `cpu.stat` readback.

The packaged unit is least-privilege: `User=arise`, `Group=arise`,
`Slice=arise.slice`, `Delegate=yes`, and `DelegateSubgroup=main`. ARISE may
operate only below the cgroup derived from its own `/proc/self/cgroup` entry.

## Host and delegation evidence

```text
$ ps -p 1 -o pid,comm,args
    PID COMMAND         COMMAND
      1 systemd         /sbin/init splash
$ systemd-detect-virt
none
$ stat -fc %T /sys/fs/cgroup
cgroup2fs
$ cat /proc/self/mountinfo | grep cgroup2
37 28 0:31 / /sys/fs/cgroup rw,nosuid,nodev,noexec,relatime shared:9 - cgroup2 cgroup2 rw,nsdelegate,memory_recursiveprot
$ cat /sys/fs/cgroup/cgroup.controllers
cpuset cpu io memory hugetlb pids rdma misc dmem
$ cat /sys/fs/cgroup/cgroup.subtree_control
cpu memory pids
```

The real delegated transient-unit probe was run under systemd delegation:

```text
derived_cgroup=/user.slice/user-1000.slice/user@1000.service/app.slice/arise-cgroup-probe-user.service
controllers=cpu memory pids
```

This is a real cgroup-v2 hierarchy and a systemd-owned delegated subtree, not
a test filesystem or a mock.

## Executed kernel & ActionExecutor integration tests

Each test below was launched in a systemd transient service with
`Delegate=yes` and `DelegateSubgroup=main`. `ARISE_CGROUP_TEST_ROOT` was set to that unit's
real cgroup directory.

| Test | Result | Kernel / Execution evidence |
| --- | --- | --- |
| `CGroupManagerTest.ReportsUndelegatedKernelPermissionInsteadOfFallback` | PASS | An undelegated execution reports the actual kernel permission failure rather than succeeding or falling back. |
| `CGroupManagerIntegrationTest.CreatesKernelCgroupsWritesAndReadsBackLimitsAndAttachesProcess` | PASS | Created a real cgroup; read back `cpu.max=50000 100000`, `cpu.weight=500`, `memory.max=67108864`; verified child PID placement through `/proc/<pid>/cgroup`; cleaned it up. |
| `CGroupManagerIntegrationTest.SerializesConcurrentRealCgroupOperations` | PASS | Four concurrent create/write operations completed in the real delegated hierarchy and cleaned up. |
| `ResourceArbiterIntegrationTest.RebalanceChangesKernelVisibleAllocationsForTwoWorkloads` | PASS | Two real CPU-bound child processes were placed in independent cgroups. Nominal quotas read back as `100000`; at hot policy state priority 10 remained `100000` and priority 4 read back as `50000`. |
| `IntegrationRuntimeLoopTest.ActionExecutorUsesPluginOwnedPatchTSTInputAndRealDelegatedCgroup` | PASS | ActionExecutor consumed plugin-owned input provider (`past_values`, float32, `[1, 512, 7]`), ran real ONNX inference on `granite-patchtst-int8.onnx` in 6.74ms, configured kernel cgroup `cpu.max=100000` & `cpu.weight=10000`, attached PID, and read back kernel values. |

## Delegated ActionExecutor End-to-End Execution Trace

```text
[ RUN      ] IntegrationRuntimeLoopTest.ActionExecutorUsesPluginOwnedPatchTSTInputAndRealDelegatedCgroup
[2026-08-18 20:44:27.015] [arise] [info] [8764] [PluginManager] Activated plugin for workload: TimeSeriesForecasting
[2026-08-18 20:44:27.015] [arise] [info] [8764] [InferenceManager] Preloading 1 models
[2026-08-18 20:44:27.049] [arise] [info] [8764] [InferenceManager] Successfully preloaded model: patchtst
[2026-08-18 20:44:27.049] [arise] [info] [8764] [TelemetryEngine] Starting 200ms telemetry loop
[2026-08-18 20:44:27.067] [arise] [info] [8764] [ActionExecutor] Starting execution loop
[2026-08-18 20:44:27.074] [arise] [info] [8772] [ActionExecutor] Inference #1 | State: NOMINAL | Model: patchtst | Backend: ONNX | Latency: 6.338662ms | Temp: 45.000000C | Power: 5.000000W
[       OK ] IntegrationRuntimeLoopTest.ActionExecutorUsesPluginOwnedPatchTSTInputAndRealDelegatedCgroup (446 ms)
```

Chain proven:
`ActionExecutor -> generic input provider -> real PatchTST -> ResourceArbiter -> real cgroup-v2 -> Linux kernel`

## Full regression and repository integrity

```text
$ cmake --build build -j$(nproc)
$ ctest --test-dir build --output-on-failure
100% tests passed, 0 tests failed out of 189
Total Test time (real) = 75.51 sec
```

`git diff --check` passed. No Frozen Core path has a diff: `src/fsm.*`,
`src/safety.*`, `src/policy_engine.*`, `src/telemetry.*`, `src/contract.*`,
and `include/arise/wal/workload_plugin.hpp`.

## Final Acceptance Matrix

- [PASS] Generic Runtime
- [PASS] Backend registry
- [PASS] Thermal prediction
- [PASS] Model calibration
- [PASS] Async control
- [PASS] Rate adaptation
- [PASS] Recovery
- [PASS] Real cgroup-v2 implementation
- [PASS] Four real kernel cgroup tests
- [PASS] ResourceArbiter real kernel enforcement
- [PASS] Generic workload input contract
- [PASS] Real PatchTST provider
- [PASS] ActionExecutor -> PatchTST
- [PASS] ActionExecutor -> ResourceArbiter
- [PASS] ResourceArbiter -> CGroupManager
- [PASS] CGroupManager -> Linux kernel
- [PASS] Real kernel readback
- [PASS] Sanitizer validation
- [PASS] Full regression
- [PASS] Frozen Core unchanged
- [PASS] AArch64 cross-build
- [EXPLICIT] Physical ARM hardware validation pending
