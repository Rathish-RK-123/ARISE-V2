# ARISE VERSION 2 — Raspberry Pi Physical Execution & Validation Checklist

## 1. Overview
This checklist provides an exact, reproducible 10-step protocol for deploying, installing, running, and validating **ARISE VERSION 2** on physical ARM64 hardware (Raspberry Pi 4 Model B, Raspberry Pi 5, or compatible ARM64 single-board computer running 64-bit Raspberry Pi OS / Debian Bookworm).

---

## 2. Step-by-Step Execution Protocol

### Step 1: Package Transfer & SHA-256 Checksum Verification
On the host build system:
```bash
# Generate SHA-256 checksums
sha256sum arise-0.1.0-aarch64.deb arise-0.1.0-aarch64.tar.gz > SHA256SUMS.aarch64

# Copy package and checksums to Raspberry Pi
scp arise-0.1.0-aarch64.deb arise-0.1.0-aarch64.tar.gz SHA256SUMS.aarch64 pi@<RASPBERRY_PI_IP>:/tmp/
```

On the Raspberry Pi:
```bash
cd /tmp
sha256sum -c SHA256SUMS.aarch64
```

---

### Step 2: Package Installation
Run the non-interactive installation script or `dpkg`:
```bash
# Option A: Using Debian package manager
sudo dpkg -i /tmp/arise-0.1.0-aarch64.deb || sudo apt-get install -f -y

# Option B: Using automated installation script
sudo ./scripts/install_arise.sh install
```

---

### Step 3: User/Group & Filesystem Permissions Audit
Verify system user allocation and FHS layout permissions:
```bash
# Verify user and group
id arise

# Verify directory permissions
ls -ld /etc/arise /var/lib/arise /var/log/arise /run/arise
# Expected: owned by arise:arise with 0755/0750 permissions
```

---

### Step 4: Systemd Service Unit Verification
Inspect unit file installation and configuration:
```bash
sudo systemctl daemon-reload
systemctl cat arised.service
# Verify User=arise, Group=arise, Slice=arise.slice, Delegate=yes, DelegateSubgroup=main
```

---

### Step 5: Service Enable & Daemon Startup
Enable and start the ARISE daemon:
```bash
sudo systemctl enable arised
sudo systemctl start arised
sudo systemctl status arised --no-pager
```

---

### Step 6: Hardware Capability Discovery Audit
Query live capability discovery from `arise-status`:
```bash
arise-status --json
# Verify:
# - CPU Architecture: aarch64
# - Core Count (e.g. 4 cores for BCM2711 / BCM2712)
# - SIMD Flags: neon / asimd
# - Thermal Zone / Hwmon temperatures
# - CGroup v2 delegation status
```

---

### Step 7: Real Workload Execution (PatchTST TimeSeries)
Execute PatchTST time-series inference on real climate series data:
```bash
# Run real workload CLI query
/usr/sbin/arise-status --workload PatchTST --input /var/lib/arise/data/timeseries_jena_climate_512x7.csv

# Inspect daemon status export
cat /run/arise/status.json | jq .
```

---

### Step 8: Resource Control & CGroup v2 Kernel Verification
Verify Linux kernel cgroup v2 allocation adjustments:
```bash
# Check cgroup path
cat /proc/$(pgrep arised)/cgroup

# Inspect cgroup limits
cat /sys/fs/cgroup/arise.slice/arised.service/main/cpu.max
cat /sys/fs/cgroup/arise.slice/arised.service/main/memory.max
```

---

### Step 9: Thermal & Degradation Telemetry Test
Monitor thermal zones under sustained workload execution:
```bash
# Watch thermal status
watch -n 1 "cat /sys/class/thermal/thermal_zone0/temp"

# Query arise-status observability
arise-status --telemetry
```

---

### Step 10: Daemon Lifecycle & Restart Cleanliness
Verify clean SIGTERM shutdown and service restart:
```bash
# Test service restart
sudo systemctl restart arised
sudo systemctl status arised --no-pager

# Check journal log for clean shutdown/startup
sudo journalctl -u arised -n 50 --no-pager
```
