# Phase 3 ARM64 validation

## Host verification

The implementation uses Linux cgroup-v2 control files and POSIX file
descriptors (`openat`, `mkdirat`, `write`, and `read`); it has no x86-specific
resource-management interface. Cgroup availability is discovered at runtime,
and failures are reported as unavailable rather than emulated.

## AArch64 cross-build

Run from the repository root:

```sh
cmake -S . -B build-aarch64-phase3 \
  -DCMAKE_TOOLCHAIN_FILE=cmake/aarch64-toolchain.cmake \
  -DARISE_USE_ONNX=ON
cmake --build build-aarch64-phase3 -j"$(nproc)"
file build-aarch64-phase3/arised build-aarch64-phase3/arise-arbiterd
```

Expected `file` output identifies each executable as `ELF 64-bit ... ARM aarch64`. This is a compilation check only, not physical execution evidence.

## Required physical-host procedure

Install on a systemd host that supports `Delegate=` and `DelegateSubgroup=`.
Build and install the package first:

```sh
cmake -S . -B build -DARISE_USE_ONNX=ON -DARISE_USE_WHISPERCPP=ON
cmake --build build -j"$(nproc)"
sudo cmake --install build
sudo systemd-sysusers
sudo systemctl daemon-reload
```

Then enable and inspect the real daemon:

```sh
sudo systemctl enable --now arised.service
sudo systemctl show arised.service -p ControlGroup -p Delegate
sudo systemctl status arised.service
sudo -u arise cat /proc/$(systemctl show -p MainPID --value arised.service)/cgroup
```

Run the real kernel integration suite *inside its own delegated systemd unit*.
The test derives its boundary from `/proc/self/cgroup`; do not point a shell
outside the unit at another service's cgroup path.

```sh
sudo systemd-run --wait --collect --pipe --unit=arise-cgroup-acceptance \
  --property=Delegate=yes --property=DelegateSubgroup=main \
  --uid=arise --gid=arise \
  "$(pwd)/build/tests/arise_arbiter_test" \
  --gtest_filter='CGroupManagerIntegrationTest.*:ResourceArbiterIntegrationTest.*'
```

Expected output is verified `cpu.max`, `cpu.weight`, `memory.max`, and
`cgroup.procs` readback from kernel cgroup-v2 files, plus real `cpu.stat`
usage/throttling counters from the CPU-bound two-worker test. The test reports
observed counters but does not claim a deterministic CPU ratio. A permission
error, missing CPU controller, or skipped test means host delegation is
incomplete; it is not evidence of enforcement.

For an inspectable live service cgroup, use:

```sh
sudo systemctl show arised.service -p ControlGroup -p Delegate
cg=$(systemctl show --value --property=ControlGroup arised.service)
sudo cat /sys/fs/cgroup"$cg"/cgroup.controllers
sudo cat /sys/fs/cgroup"$cg"/cgroup.subtree_control
sudo find /sys/fs/cgroup"$cg"/arise-workloads -maxdepth 2 \
  \( -name cpu.max -o -name cpu.weight -o -name cgroup.procs -o -name cpu.stat \) -print -exec cat {} \;
```

## Still pending

Physical execution, thermal/power telemetry, and cgroup enforcement on a
Raspberry Pi, Jetson, or RK3588 remain **PENDING** until these commands run on
that hardware. Cross-compilation cannot establish them.
