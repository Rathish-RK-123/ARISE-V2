#!/usr/bin/env python3
"""A/B/recovery thermal experiment on a built arised. Real sensors only.

A: default limits (74/68 C), so ARISE should not adapt: the uncontrolled baseline.
B: same binary, model, input and loop, with the time-series limits LOWERED so
   that adaptation can be observed without unsafe heating.
C: the rest of run B, watching whether the rate returns after cooling.
CPU quota enforcement is off in both runs, so adaptation is the only difference.
Power and current are NOT MEASURED; record them with external hardware.
"""
import argparse, csv, datetime, json, os, re, signal, statistics, subprocess, sys, time
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
ABORT_C = 80.0
LINE = re.compile(r"^\[([\d\- :.]+)\].*?(?:Inference #\d+ \| State: (\S+) .*?Temp: ([\d.]+|n/a)"
                  r"|Adaptation: (\S+) -> (\S+))")


def read(path, default=""):
    try:
        return Path(path).read_text().strip("\0\n ")
    except OSError:
        return default


def temperature_zone():
    zones = sorted(Path("/sys/class/thermal").glob("thermal_zone*"))
    for wanted in ("cpu-thermal", "x86_pkg_temp", "soc_thermal"):
        for zone in zones:
            if read(zone / "type") == wanted:
                return zone / "temp", wanted
    # Same fallback as the daemon; never acceptable on a Pi, which has cpu-thermal.
    if zones and "Raspberry Pi" not in read("/proc/device-tree/model"):
        return zones[0] / "temp", read(zones[0] / "type")
    sys.exit("BLOCKED: no recognised CPU thermal zone; nothing to measure")


def cpu_times():
    values = [int(v) for v in read("/proc/stat").splitlines()[0].split()[1:9]]
    return sum(values), values[3] + values[4]


def process_ticks(pid):
    fields = read(f"/proc/{pid}/stat").rsplit(") ", 1)[-1].split()
    return int(fields[11]) + int(fields[12])


def rss_kb(pid):
    match = re.search(r"^VmRSS:\s+(\d+)", read(f"/proc/{pid}/status"), re.M)
    return int(match.group(1)) if match else 0


def firmware_throttle():
    try:
        return subprocess.run(["vcgencmd", "get_throttled"], capture_output=True, text=True,
                              timeout=2).stdout.strip() or "unavailable"
    except (OSError, subprocess.TimeoutExpired):
        return "unavailable"


class Daemon:
    def __init__(self, args, out, name, extra_env):
        run = out / f"run-{name}"
        run.mkdir(parents=True, exist_ok=True)
        contract = out / "contract.yaml"
        contract.write_text((REPO / "configs/arise.yaml").read_text()
                            .replace("/var/lib/arise/models/", f"{REPO}/models/"))
        env = {k: v for k, v in os.environ.items() if not k.startswith("ARISE_")}
        env.update(ARISE_PLUGIN_DIR=str(args.build), ARISE_RUN_DIR=str(run), NO_COLOR="1",
                   ARISE_DIAGNOSTICS_PATH=str(run / "diagnostics.jsonl"),
                   ARISE_OBSERVATION_DATA_PATH=str(REPO / "tests/fixtures/timeseries_jena_climate_512x7.csv"),
                   **extra_env)
        self.log = out / f"{name}.log"
        with self.log.open("w") as stream:
            self.process = subprocess.Popen([str(args.build / "arised"), str(contract)],
                                            stdout=stream, stderr=subprocess.STDOUT, env=env, cwd=run)

    def wait_for(self, text, seconds=60):
        end = time.time() + seconds
        while time.time() < end:
            if text in self.log.read_text(errors="replace"):
                return
            if self.process.poll() is not None:
                break
            time.sleep(0.2)
        self.stop()
        sys.exit(f"FAIL: '{text}' not seen; see {self.log}")

    def stop(self):
        if self.process.poll() is None:
            self.process.send_signal(signal.SIGTERM)
            try:
                self.process.wait(15)
            except subprocess.TimeoutExpired:
                self.process.kill()
                self.process.wait()
        return self.process.returncode


def run_phase(args, out, name, seconds, extra_env, zone, writer):
    daemon = Daemon(args, out, name, extra_env)
    samples = []
    try:
        daemon.wait_for("Workload ARMED")
        daemon.process.send_signal(signal.SIGUSR1)
        daemon.wait_for("Inference #1 ")
        pid, hz = daemon.process.pid, os.sysconf("SC_CLK_TCK")
        start = last = time.time()
        ticks, (total, idle) = process_ticks(pid), cpu_times()
        while time.time() - start < seconds:
            time.sleep(1)
            if daemon.process.poll() is not None:
                sys.exit(f"FAIL: daemon exited during {name}; see {daemon.log}")
            now, new_ticks, (new_total, new_idle) = time.time(), process_ticks(pid), cpu_times()
            row = {"phase": name, "t_s": round(now - start, 1), "epoch_s": round(now, 3), "temp_c": int(read(zone)) / 1000,
                   "daemon_cpu_pct": round(100 * (new_ticks - ticks) / hz / (now - last), 1),
                   "system_cpu_pct": round(100 * (1 - (new_idle - idle) / max(1, new_total - total)), 1),
                   "rss_kb": rss_kb(pid), "firmware_throttle": firmware_throttle()}
            last, ticks, total, idle = now, new_ticks, new_total, new_idle
            writer.writerow(row)
            samples.append(row)
            if row["temp_c"] >= ABORT_C:
                sys.exit(f"ABORTED: {row['temp_c']} C reached the {ABORT_C} C safety limit")
    finally:
        code = daemon.stop()
    return samples, parse_log(daemon.log), code


def parse_log(path):
    events = []
    for line in path.read_text(errors="replace").splitlines():
        match = LINE.match(line)
        if not match:
            continue
        stamp = datetime.datetime.strptime(match[1], "%Y-%m-%d %H:%M:%S.%f").timestamp()
        if match[2]:
            events.append(("inference", stamp, match[2], None if match[3] == "n/a" else float(match[3])))
        else:
            events.append(("transition", stamp, match[4], match[5]))
    return events


def rates(events):
    """Inferences per second in each state, from gaps between consecutive log lines."""
    gaps, previous = {}, None
    for event in events:
        if event[0] == "transition":
            previous = None
            continue
        if previous:
            gaps.setdefault(event[2], []).append(event[1] - previous)
        previous = event[1]
    return {state: round(1 / statistics.mean(values), 2) for state, values in gaps.items()}


def latencies(events, throttle):
    hot = transition = previous = None
    detection = adaptation = None
    for event in events:
        if event[0] == "inference":
            if hot is None and event[3] is not None and event[3] >= throttle:
                hot = event[1]
            if transition and adaptation is None and previous and event[1] - previous >= 0.8:
                adaptation = round(event[1] - transition, 3)
            previous = event[1]
        elif event[3] == "REDUCE_INFERENCE_FREQUENCY" and transition is None:
            transition = event[1]
            detection = None if hot is None else round(max(0.0, transition - hot), 3)
    return detection, adaptation


def by_state(samples, events):
    """CPU and temperature per adaptation state; a whole-run average hides it."""
    changes = [(e[1], e[3]) for e in events if e[0] == "transition"]
    groups, recovered = {}, False
    for sample in samples:
        state = "NOMINAL"
        for stamp, new_state in changes:
            if stamp <= sample["epoch_s"]:
                recovered = recovered or (state != "NOMINAL" and new_state == "NOMINAL")
                state = new_state
        key = "NOMINAL_after_recovery" if recovered and state == "NOMINAL" else state
        groups.setdefault(key, []).append(sample)
    return {key: {"samples": len(rows),
                  "daemon_cpu_pct_avg": round(statistics.mean(r["daemon_cpu_pct"] for r in rows), 1),
                  "temp_c_avg": round(statistics.mean(r["temp_c"] for r in rows), 2)}
            for key, rows in groups.items()}


def summarise(samples):
    pick = lambda key: [s[key] for s in samples]
    return {"seconds": samples[-1]["t_s"],
            "temp_c_avg": round(statistics.mean(pick("temp_c")), 2), "temp_c_peak": max(pick("temp_c")),
            "daemon_cpu_pct_avg": round(statistics.mean(pick("daemon_cpu_pct")), 1),
            "system_cpu_pct_avg": round(statistics.mean(pick("system_cpu_pct")), 1),
            "rss_kb_avg": round(statistics.mean(pick("rss_kb"))), "rss_kb_peak": max(pick("rss_kb")),
            "firmware_throttle_values": sorted(set(pick("firmware_throttle")))}


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawTextHelpFormatter)
    parser.add_argument("--build", type=Path, default=REPO / "build")
    parser.add_argument("--out", type=Path)
    parser.add_argument("--a-seconds", type=int, default=600)
    parser.add_argument("--b-seconds", type=int, default=900, help="includes the recovery watch (C)")
    parser.add_argument("--cooldown-seconds", type=int, default=600)
    parser.add_argument("--throttle", type=float, help="default: derived from run A")
    parser.add_argument("--recover", type=float)
    args = parser.parse_args()
    args.build = args.build.resolve()
    if not (args.build / "arised").exists():
        sys.exit(f"BLOCKED: no arised in {args.build}")
    out = (args.out or REPO / "validation_logs" / "pi" / time.strftime("thermal-%Y%m%d-%H%M%S")).resolve()
    out.mkdir(parents=True, exist_ok=True)

    model = read("/proc/device-tree/model", "no device-tree model")
    is_pi = "Raspberry Pi" in model
    zone, zone_type = temperature_zone()
    if not is_pi:
        print(f"WARNING: this is not a Raspberry Pi ({model}). Results are not Pi validation.")
    idle = []
    for _ in range(15):
        idle.append(int(read(zone)) / 1000)
        time.sleep(1)
    idle_c = statistics.median(idle)
    print(f"idle temperature {idle_c:.1f} C ({zone_type})")

    with (out / "samples.csv").open("w", newline="") as stream:
        writer = csv.DictWriter(stream, ["phase", "t_s", "epoch_s", "temp_c", "daemon_cpu_pct",
                                         "system_cpu_pct", "rss_kb", "firmware_throttle"])
        writer.writeheader()
        print(f"A: baseline for {args.a_seconds}s")
        a, a_events, a_code = run_phase(args, out, "A", args.a_seconds, {}, zone, writer)
        settled = statistics.median([s["temp_c"] for s in a[-max(1, len(a) // 3):]])
        rise = settled - idle_c
        throttle = args.throttle if args.throttle is not None else \
            round(idle_c + 0.6 * rise if rise >= 3 else settled)
        throttle = min(74.0, max(30.0, float(throttle)))
        recover = args.recover if args.recover is not None else throttle - 2
        print(f"workload raised temperature by {rise:.1f} C; throttle={throttle} recover={recover}")

        waited = time.time()
        while time.time() - waited < args.cooldown_seconds and int(read(zone)) / 1000 > idle_c + 2:
            time.sleep(5)
        start_c = int(read(zone)) / 1000
        print(f"B/C: controlled run for {args.b_seconds}s, starting at {start_c:.1f} C")
        b, b_events, b_code = run_phase(args, out, "B", args.b_seconds,
                                        {"ARISE_TS_THROTTLE_C": str(throttle),
                                         "ARISE_TS_RECOVER_C": str(recover)}, zone, writer)

    transitions = [(e[2], e[3]) for e in b_events if e[0] == "transition"]
    detection, adaptation = latencies(b_events, throttle)
    b_rates = rates(b_events)
    lowered = b_rates.get("REDUCE_INFERENCE_FREQUENCY")
    nominal = rates(a_events).get("NOMINAL")
    verdict = {
        "baseline_free_of_adaptation": "PASS" if not any(e[0] == "transition" for e in a_events) else "FAIL",
        "adaptation_triggered": "PASS" if any(t[1] == "REDUCE_INFERENCE_FREQUENCY" for t in transitions) else "NOT TESTED",
        "inference_rate_reduced": "NOT TESTED" if lowered is None else
                                  ("PASS" if nominal and lowered < 0.6 * nominal else "FAIL"),
        "rate_restored_after_cooling": "PASS" if ("REDUCE_INFERENCE_FREQUENCY", "NOMINAL") in transitions
                                       else "NOT TESTED",
        "temperature_comparison": "INCONCLUSIVE (workload heats the board by under 3 C)" if rise < 3
                                  else "see table",
        "current_and_power": "NOT MEASURED",
        "clean_exit": "PASS" if a_code == 0 and b_code == 0 else "FAIL",
    }
    result = {"platform": model, "is_raspberry_pi": is_pi, "idle_c": idle_c, "rise_in_a_c": round(rise, 2),
              "throttle_c": throttle, "recover_c": recover, "b_start_c": start_c,
              "A": summarise(a), "B": summarise(b), "rate_hz_A": rates(a_events), "rate_hz_B": b_rates,
              "detection_latency_s": detection, "adaptation_latency_s": adaptation,
              "by_state_A": by_state(a, a_events), "by_state_B": by_state(b, b_events),
              "transitions_B": transitions, "verdict": verdict}
    (out / "summary.json").write_text(json.dumps(result, indent=2) + "\n")
    lines = [f"# Thermal experiment: {model}", "",
             "" if is_pi else "**Not a Raspberry Pi. This is not Pi validation.**", "",
             f"Idle {idle_c:.1f} C, throttle {throttle} C, recover {recover} C. Current/power: NOT MEASURED.", "",
             "| Quantity | A (no adaptation) | B+C (adaptation) |", "|---|---|---|"]
    lines += [f"| {key} | {result['A'][key]} | {result['B'][key]} |" for key in result["A"]]
    lines += [f"| inference rate by state (Hz) | {result['rate_hz_A']} | {b_rates} |", "",
              f"Detection latency: {'not measurable (already above the limit at activation)' if detection is None else f'{detection} s'}. "
              f"Adaptation latency: {adaptation} s.",
              f"CPU and temperature by state, A: {result['by_state_A']}",
              f"CPU and temperature by state, B: {result['by_state_B']}",
              f"Transitions in B: {transitions}", "", "| Check | Result |", "|---|---|"]
    lines += [f"| {key} | {value} |" for key, value in verdict.items()]
    (out / "summary.md").write_text("\n".join(lines) + "\n")
    print("\n".join(lines))
    print(f"\nwritten to {out}")
    return 1 if "FAIL" in verdict.values() else 0


if __name__ == "__main__":
    sys.exit(main())
