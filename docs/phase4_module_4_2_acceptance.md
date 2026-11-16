# ARISE VERSION 2 — Phase 4.2 Heterogeneous Hardware & Accelerator Capability Discovery Acceptance Document

## 1. Overview
Phase 4.2 introduces a generic, non-blocking hardware capability discovery engine for ARISE VERSION 2. The discovery framework automatically inspects Linux kernel sysfs and procfs interfaces without requiring proprietary vendor SDKs, root privileges, or domain-specific assumptions.

## 2. Architecture & Discovered Capabilities
The capability model ([`include/arise/hardware/accelerator_inventory.hpp`](file:///home/rk/ARISE_VERSION_2/include/arise/hardware/accelerator_inventory.hpp), [`src/hardware/accelerator_inventory.cpp`](file:///home/rk/ARISE_VERSION_2/src/hardware/accelerator_inventory.cpp)) captures:

- **CPU Capabilities**:
  - Architecture (`x86_64`, `aarch64`)
  - Vendor & Model name
  - Logical & Physical core count
  - SIMD features (`avx2`, `avx512f`, `neon`, `fma`, `sse4_2`, `vnnv`, `sve`, etc.)
  - Scaling frequency (`scaling_cur_freq`, `scaling_max_freq`) & active governor
  - CPU frequency controllability status

- **GPU Capabilities**:
  - DRM card inspection (`/sys/class/drm/card*`)
  - Vendor identity & device driver module
  - Device node availability (`/dev/dri/card*`, `/dev/dri/renderD*`)
  - Distinction between `Detected`, `Available`, `Controllable`, `Unavailable`, and `Unknown` states

- **NPU & Edge Accelerator Capabilities**:
  - Kernel accel devices (`/sys/class/accel/accel*`)
  - Platform accelerators (`/sys/bus/platform/devices/*npu*`, `*tpu*`, `*ai*`)
  - Device node availability (`/dev/accel/*`, `/dev/apex_0`, `/dev/galcore`, etc.)

- **Memory Capabilities**:
  - Total & available RAM
  - Total & available Swap
  - Cgroup v2 memory limit (`memory.max`) & memory controllability status

- **Thermal & Power Capabilities**:
  - Thermal zones count & primary zone temperature (`/sys/class/thermal/thermal_zone*`)
  - Hwmon sensors count (`/sys/class/hwmon/hwmon*`)
  - Power supply interfaces

- **Kernel & OS Capabilities**:
  - Cgroup v2 mounted status
  - Available controllers (`cpu`, `memory`, `pids`)
  - Systemd delegation status

## 3. Runtime & Status CLI Integration
- `HardwareDiscoveryManager::discover()` runs during daemon startup in < 5ms without blocking daemon initialization.
- [`ActionExecutor`](file:///home/rk/ARISE_VERSION_2/src/action_executor.cpp) exports `cpu_arch`, `cpu_cores`, `gpu_detected`, `npu_detected`, `total_ram_mb`, and `cgroup_v2_mounted` to `/run/arise/status.json`.
- `arise-status` CLI dynamically displays discovered hardware capabilities alongside daemon status.

## 4. Verification & Testing Evidence
- **CTest Verification**: **100% CTest Passed (137/137)** including 8 dedicated hardware discovery tests in `arise_hardware_discovery_test`.
- **Systemd Delegated CGroup Enforcement**: Verified via transient systemd unit (`systemd-run --user --property=Delegate=yes --property=DelegateSubgroup=main`).
- **Frozen Core Integrity**: `fsm.cpp/hpp`, `safety.cpp/hpp`, `policy_engine.cpp/hpp`, `telemetry.cpp/hpp`, `contract.cpp/hpp`, `workload_plugin.hpp` remain **100% UNMUTATED (0 changes)**.
- **Portability & Security**: Operates as least-privileged user without root privileges; gracefully degrades to `unknown`/`unavailable` when sysfs nodes are missing or unreadable.
