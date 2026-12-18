# Raspberry Pi 4 verification

**Status (2026-12-18): partly validated** on a Pi 4; kernel resource limits and the installed service are not. See [the report](PHASE5_PHASE6_RASPBERRY_PI4_REPORT.md).

## Run it

```bash
# laptop
scripts/pi/deploy.sh <user>@<pi-address>
# Pi
cd ~/ARISE-V2 && scripts/pi/verify.sh
```

Needs on the Pi: CMake 3.28+ (Raspberry Pi OS Trixie or newer; Bookworm ships 3.25), g++, git, python3, a network connection for dependencies, and `cpu` and `memory` in `/sys/fs/cgroup/cgroup.controllers`. Installing packages or changing boot settings is a manual decision; the scripts do neither and use no `sudo`.

`verify.sh` writes to `validation_logs/pi/<time>/`: platform details, build and test logs, delegated cgroup tests, the lifecycle check (10-minute soak) and the thermal experiment. The unit-test step is expected to report FAIL until the missing models and fixtures listed in `RASPBERRY_PI_ISSUES.md` are supplied; read its log rather than the summary line.

## Thermal experiment (`scripts/pi/thermal_experiment.py`)

| Run | What happens |
|---|---|
| A | Time-series model at up to 5 Hz, default limits (throttle 74 °C). Adaptation is not expected to fire |
| B | Same binary, model, input and loop, with limits lowered so adaptation fires |
| C | The rest of run B: does the rate return after cooling? |

CPU quota enforcement is off in A and B, so thermal adaptation is the only difference.

The limits are lowered with `ARISE_TS_THROTTLE_C` and `ARISE_TS_RECOVER_C`. They apply to the time-series plugin only and **cannot raise** the built-in 74 °C / 68 °C limits. By default the script derives them from run A. Set your own with `--throttle` and `--recover`.

Safety: no stress load is added, and the script stops at 80 °C.

Outputs: `summary.md`, `summary.json`, `samples.csv` (1 s samples of temperature, CPU, memory, firmware throttle flags) and the daemon logs.

If the workload warms the board by less than 3 °C, the temperature comparison is reported as INCONCLUSIVE. Compare runs only at similar ambient temperature and cooling.

## Current and power

**NOT MEASURED.** The software measures neither. With a USB-C inline meter or an INA219/INA226 on the supply, record time-stamped readings during A and B and keep them next to `samples.csv`. Do not infer current from temperature.
