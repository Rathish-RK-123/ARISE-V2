# ARISE VERSION 2 — ARM64 (Raspberry Pi / Edge Device) Validation Procedure

## 1. Overview
This document provides exact, reproducible steps for deploying and validating ARISE VERSION 2 on physical ARM64 Linux hardware (e.g. Raspberry Pi 4/5, NVIDIA Jetson, or ARM64 edge servers).

## 2. Step-by-Step Validation Walkthrough

### Step 1: Package & Binary Transfer
Transfer the cross-compiled ARM64 build artifacts or source tree to the ARM64 host:
```bash
scp -r ./build-aarch64 user@edge-device:/opt/arise-build
```

### Step 2: Isolated FHS Installation
On the target ARM64 device, run prefix installation:
```bash
cmake --install build-aarch64 --prefix /usr/local
```

### Step 3: Daemon Startup & Verification
Verify daemon entrypoint initialization:
```bash
sudo systemctl daemon-reload
sudo systemctl start arised
sudo systemctl status arised
```

### Step 4: Hardware Discovery Inspection
Verify hardware discovery output via `arise-status`:
```bash
arise-status
```
Expected output displays: `cpu_arch : aarch64`, logical cores, SIMD capabilities (`NEON`, `SVE`), thermal zones, memory totals, and cgroup v2 controller availability.

### Step 5: Thermal Telemetry
Inspect live thermal sensors:
```bash
cat /sys/class/thermal/thermal_zone0/temp
```

### Step 6: Real Workload Execution
Submit an inference workload (e.g. PatchTST TimeSeries or Whisper ASR) and verify model loading.

### Step 7: Resource Control (CGroup-v2)
Verify kernel CPU & Memory allocation under `/sys/fs/cgroup/arise.slice`:
```bash
cat /sys/fs/cgroup/arise.slice/cpu.max
cat /sys/fs/cgroup/arise.slice/cpu.stat
```

### Step 8: QoS Adaptation
Trigger thermal/power stress and verify state transition to `REDUCE_INFERENCE_FREQUENCY` or `DEGRADED`.

### Step 9: Thermal Recovery
Clear thermal load and verify recovery transition back to `NOMINAL` / `HEALTHY`.

### Step 10: Graceful Shutdown
Stop the service and verify process termination and log cleanup:
```bash
sudo systemctl stop arised
```
