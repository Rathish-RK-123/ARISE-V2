#!/usr/bin/env python3
"""Summarises one scripts/predictive_eval.sh run as JSON on stdout.

Everything is computed from the run directory: arised.log (inference latency),
series.csv (daemon CPU), load_events.txt (when load started and stopped),
run/diagnostics.jsonl (proactive_slowdown / proactive_relax) and
last-forecast.json (scored forecasts).
"""
import json
import re
import statistics
import sys
from pathlib import Path


def main() -> None:
    out, mode, load = Path(sys.argv[1]), sys.argv[2], sys.argv[3]
    result = {"mode": mode, "load": load}

    latencies = [float(m.group(1)) for m in re.finditer(r"Inference #\d+ .*?Latency: ([0-9.]+)ms", (out / "arised.log").read_text(errors="ignore"))]
    result["inferences"] = len(latencies)
    if latencies:
        ordered = sorted(latencies)
        result["latency_ms"] = {"mean": round(statistics.fmean(latencies), 1), "p50": round(ordered[len(ordered) // 2], 1),
                                "p95": round(ordered[int(len(ordered) * 0.95) - 1], 1)}

    rows = [line.split(",") for line in (out / "series.csv").read_text().splitlines()[1:] if line.count(",") == 7]
    if len(rows) > 1:
        ticks = int(rows[-1][1]) - int(rows[0][1])
        seconds = int(rows[-1][0]) - int(rows[0][0])
        result["daemon_cpu_pct_of_one_core"] = round(100.0 * ticks / 100.0 / max(seconds, 1), 1)
        result["max_rss_mb"] = round(max(int(r[2]) for r in rows) / 1024.0, 1)

    # Load windows from the recorded on/off events.
    windows, start = [], None
    for line in (out / "load_events.txt").read_text().splitlines():
        stamp, kind = line.split()
        if kind == "on" and start is None:
            start = int(stamp)
        elif kind == "off" and start is not None:
            windows.append((start, int(stamp)))
            start = None
    if start is not None:
        windows.append((start, 10**18))
    result["load_windows"] = len(windows)

    events = []
    diag = out / "run" / "diagnostics.jsonl"
    if diag.exists():
        for line in diag.read_text().splitlines():
            try:
                record = json.loads(line)
            except ValueError:
                continue
            if record.get("event") in ("proactive_slowdown", "proactive_relax"):
                events.append((record["time_ms"], record["event"]))
    slowdowns = [t for t, e in events if e == "proactive_slowdown"]
    result["slowdowns"] = len(slowdowns)
    result["relaxations"] = len(events) - len(slowdowns)
    in_load = [t for t in slowdowns if any(a <= t <= b + 20000 for a, b in windows)]
    result["slowdowns_during_load"] = len(in_load)
    result["slowdowns_without_load"] = len(slowdowns) - len(in_load)
    latencies_to_react = []
    for a, b in windows:
        reacted = [t - a for t in slowdowns if a <= t <= b]
        latencies_to_react.append(round(min(reacted) / 1000.0, 1) if reacted else None)
    result["seconds_from_load_start_to_slowdown"] = latencies_to_react

    forecast = out / "last-forecast.json"
    if forecast.exists():
        try:
            data = json.loads(forecast.read_text())
            result["forecast"] = {p["metric"]: {k: p[k] for k in ("evaluated", "mae", "naive_mae", "tp", "fp", "tn", "fn")}
                                  for p in data.get("predictions", [])}
            result["cpu_signal"] = data.get("cpu_signal")
            result["final_level"] = data.get("level")
        except ValueError:
            pass
    json.dump(result, sys.stdout, indent=2)
    print()


if __name__ == "__main__":
    main()
