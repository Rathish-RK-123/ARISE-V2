#!/usr/bin/env python3
"""Writes docs/assets/arise-architecture.svg (the target ARISE architecture).

Standard library only. Edit this file and rerun it to change the diagram.
"""
from html import escape
from pathlib import Path

W, H = 1600, 2160
OUT = Path(__file__).resolve().parent.parent / "docs/assets/arise-architecture.svg"

# name: (strong colour, pale fill)
C = {
    "blue": ("#1d4ed8", "#eff6ff"),
    "violet": ("#6d28d9", "#f5f3ff"),
    "teal": ("#0f766e", "#f0fdfa"),
    "amber": ("#b45309", "#fffbeb"),
    "red": ("#b91c1c", "#fef2f2"),
    "green": ("#15803d", "#f0fdf4"),
    "slate": ("#334155", "#f8fafc"),
}
parts = []


def text(x, y, value, size=18, colour="#0f172a", weight=400, anchor="middle"):
    parts.append(f'<text x="{x}" y="{y}" font-size="{size}" fill="{colour}" font-weight="{weight}" '
                 f'text-anchor="{anchor}">{escape(value)}</text>')


def rect(x, y, w, h, fill, stroke, radius=12, width=2, extra=""):
    parts.append(f'<rect x="{x}" y="{y}" width="{w}" height="{h}" rx="{radius}" fill="{fill}" '
                 f'stroke="{stroke}" stroke-width="{width}" {extra}/>')


def panel(y, h, number, title, subtitle, colour):
    strong, pale = C[colour]
    rect(24, y, W - 48, h, pale, strong, 18, 1.5)
    rect(24, y, 10, h, strong, strong, 5, 0)
    parts.append(f'<circle cx="68" cy="{y + 34}" r="18" fill="{strong}"/>')
    text(68, y + 41, str(number), 20, "#ffffff", 700)
    text(98, y + 42, title, 24, strong, 700, "start")
    text(W - 50, y + 40, subtitle, 17, "#475569", 400, "end")


def box(x, y, w, h, title, lines=(), colour="slate", solid=False):
    strong, _ = C[colour]
    rect(x, y, w, h, strong if solid else "#ffffff", strong, extra='filter="url(#shadow)"')
    main = "#ffffff" if solid else strong
    sub = "#ffffff" if solid else "#334155"
    top = y + h / 2 - (len(lines) * 21) / 2 + 7
    text(x + w / 2, top, title, 20, main, 700)
    for i, line in enumerate(lines):
        text(x + w / 2, top + 24 + i * 21, line, 16, sub)


def diamond(cx, cy, w, h, lines, colour):
    strong, pale = C[colour]
    pts = f"{cx},{cy - h / 2} {cx + w / 2},{cy} {cx},{cy + h / 2} {cx - w / 2},{cy}"
    parts.append(f'<polygon points="{pts}" fill="#ffffff" stroke="{strong}" stroke-width="2.5" filter="url(#shadow)"/>')
    for i, line in enumerate(lines):
        text(cx, cy + 6 + (i - (len(lines) - 1) / 2) * 21, line, 17, strong, 700)


def arrow(points, colour="slate", dashed=False, width=2.5):
    strong, _ = C[colour]
    path = "M" + " L".join(f"{x},{y}" for x, y in points)
    dash = ' stroke-dasharray="8 6"' if dashed else ""
    parts.append(f'<path d="{path}" fill="none" stroke="{strong}" stroke-width="{width}" '
                 f'stroke-linejoin="round" marker-end="url(#a-{colour})"{dash}/>')


def label(x, y, value, colour="slate"):
    strong, _ = C[colour]
    w = len(value) * 8.6 + 18
    rect(x - w / 2, y - 14, w, 27, "#ffffff", strong, 13, 1.2)
    text(x, y + 5, value, 15, strong, 700)


# ---------------------------------------------------------------- title
rect(0, 0, W, H, "#ffffff", "none", 0, 0)
rect(24, 20, W - 48, 100, "#0f172a", "#0f172a", 18, 0)
text(W / 2, 68, "ARISE  ·  ENGINEERING ARCHITECTURE", 36, "#ffffff", 800)
text(W / 2, 101, "Adaptive Runtime for Inference Service Continuity at the Edge", 19, "#cbd5e1")

# ---------------------------------------------------------------- 1 inputs
panel(140, 180, 1, "INPUTS", "what the operator and the board provide", "blue")
for i, (title, lines) in enumerate([
    ("QoS contract (YAML)", ["rate · latency · accuracy", "power · temperature · priority"]),
    ("Models and plugins", ["model variants per workload", "signed plugin libraries"]),
    ("Operator control", ["SIGUSR1 activate · SIGUSR2 release", "C++ runtime API"]),
    ("Board telemetry", ["temperature · power · frequency", "CPU · memory pressure"]),
]):
    box(64 + i * 376, 205, 344, 95, title, lines, "blue")

# ---------------------------------------------------------------- 2 start-up
panel(350, 250, 2, "START-UP AND LIFECYCLE", "nothing is acquired until activation", "violet")
box(64, 420, 215, 90, "Parse contract", ["validate limits"], "violet")
box(319, 420, 215, 90, "Discover plugin", ["ABI and version"], "violet")
diamond(670, 465, 190, 110, ["Signature", "valid?"], "violet")
box(810, 420, 180, 90, "ARMED", ["idle, no model"], "violet", True)
box(1100, 420, 200, 90, "Calibrate", ["load · measure", "learn thermals"], "violet")
box(1345, 420, 191, 90, "ACTIVE", ["serving"], "green", True)
arrow([(279, 465), (317, 465)], "violet")
arrow([(534, 465), (573, 465)], "violet")
arrow([(765, 465), (808, 465)], "violet")
label(787, 440, "yes", "violet")
arrow([(990, 465), (1098, 465)], "violet")
label(1044, 440, "activate", "violet")
arrow([(1300, 465), (1343, 465)], "violet")
arrow([(670, 520), (670, 545)], "red")
box(560, 547, 220, 40, "Refuse to load", (), "red")
label(700, 533, "no", "red")

# ---------------------------------------------------------------- 3 control loop
panel(630, 690, 3, "REAL-TIME CONTROL LOOP", "runs continuously while ACTIVE", "teal")
box(100, 700, 260, 100, "SENSE", ["board telemetry", "and latency"], "teal")
box(420, 700, 260, 100, "VALIDATE", ["reject missing or", "implausible readings"], "teal")
box(740, 700, 300, 100, "PREDICT", ["RC thermal model + online RLS", "CPU · memory · latency forecast"], "teal")
arrow([(360, 750), (418, 750)], "teal")
arrow([(680, 750), (738, 750)], "teal")

diamond(500, 900, 260, 130, ["Contract", "at risk?"], "amber")
arrow([(890, 800), (890, 830), (500, 830), (500, 833)], "teal")
box(740, 860, 300, 80, "STEP BACK UP", ["after a stable dwell time"], "green")
arrow([(630, 900), (738, 900)], "green")
label(685, 876, "no, calm", "green")

arrow([(1040, 900), (1072, 900), (1072, 1215), (1042, 1215)], "green")

# cascade
rect(90, 990, 970, 150, "#fffbeb", "#b45309", 14, 1.5, 'stroke-dasharray="7 5"')
text(575, 1017, "DEGRADATION CASCADE  ·  least costly step first, in the contract's priority order", 17, "#b45309", 700)
for i, (title, sub) in enumerate([
    ("1 Model", "switch to lighter"), ("2 Rate", "lower FPS"), ("3 Resolution", "scale input"),
    ("4 Backend", "move execution"), ("5 Emergency", "keep-alive + alert"),
]):
    x = 102 + i * 191
    box(x, 1035, 172, 85, title, [sub], "amber")
    if i < 4:
        arrow([(x + 172, 1077), (x + 189, 1077)], "amber")
arrow([(500, 965), (500, 988)], "amber")
label(540, 973, "yes", "amber")

box(740, 1190, 300, 95, "ENFORCE LIMITS", ["cgroup v2: cpu.max,", "cpu.weight, memory.max"], "teal")
box(380, 1190, 290, 95, "RUN INFERENCE", ["in the isolated", "plugin worker"], "green", True)
box(100, 1190, 210, 95, "OUTPUT", ["results to the", "application"], "teal")
arrow([(890, 1140), (890, 1188)], "amber")
arrow([(740, 1237), (672, 1237)], "teal")
arrow([(380, 1237), (312, 1237)], "green")
# "not at risk and already at full quality" path, and the loop back to SENSE
arrow([(370, 900), (70, 900), (70, 1165), (440, 1165), (440, 1188)], "green")
label(230, 900, "no: keep going", "green")
arrow([(525, 1285), (525, 1303), (52, 1303), (52, 750), (98, 750)], "teal", True)
label(215, 1303, "next cycle", "teal")

# safety lane
rect(1100, 690, 450, 600, "#fef2f2", "#b91c1c", 16, 2, 'stroke-dasharray="10 6"')
text(1325, 722, "INDEPENDENT SAFETY LAYER", 20, "#b91c1c", 800)
text(1325, 747, "own thread · bypasses the policy", 16, "#475569")
box(1175, 775, 300, 80, "Hardware monitor", ["direct sensor read"], "red")
diamond(1325, 960, 300, 140, ["Over 85 °C,", "sensor lost or", "watchdog expired?"], "red")
box(1175, 1100, 300, 90, "SHUTDOWN", ["safe stop · exit code 100"], "red", True)
arrow([(1325, 855), (1325, 888)], "red")
arrow([(1325, 1030), (1325, 1098)], "red")
label(1355, 1062, "yes", "red")
arrow([(1475, 960), (1515, 960), (1515, 815), (1477, 815)], "red", True)
label(1508, 995, "no", "red")
text(1325, 1235, "Works even if the control loop hangs", 17, "#b91c1c", 700)

# ---------------------------------------------------------------- 4 recovery
panel(1350, 230, 4, "FAULT DETECTION AND SELF-RECOVERY", "bounded retries, proven by real inferences", "amber")
box(64, 1425, 215, 95, "Fault detected", ["crash · hang · error", "input · resource"], "red")
box(330, 1425, 215, 95, "Diagnose", ["evidence and", "probable cause"], "amber")
box(596, 1425, 215, 95, "Restart backend", ["reload model"], "amber")
box(862, 1425, 215, 95, "Restart plugin", ["new worker process"], "amber")
diamond(1210, 1472, 180, 115, ["Inference", "verified?"], "amber")
box(1350, 1425, 190, 95, "DEGRADED", ["release, stay", "ARMED"], "red", True)
for a, b in [(279, 328), (545, 594), (811, 860), (1077, 1118)]:
    arrow([(a, 1472), (b, 1472)], "amber")
arrow([(1300, 1472), (1348, 1472)], "red")
label(1324, 1447, "no", "red")
arrow([(1210, 1530), (1210, 1552), (700, 1552)], "green")
text(690, 1558, "yes: resume the control loop", 18, "#15803d", 700, "end")

# ---------------------------------------------------------------- 5 execution plane
panel(1610, 380, 5, "EXECUTION PLANE", "a failing model cannot take the runtime down", "slate")
text(64, 1690, "PLUGIN WORKERS", 16, "#334155", 700, "start")
for i, (title, sub) in enumerate([
    ("Vision", "detection"), ("Language", "LLM"), ("Speech", "ASR · TTS"),
    ("Time series", "forecast · anomaly"), ("Robotics", "fusion · RL"), ("NLP", "text"),
]):
    box(64 + i * 249, 1702, 225, 72, title, [sub], "violet")
rect(64, 1792, 1472, 40, "#334155", "#334155", 8, 0)
text(800, 1818, "Stable C plugin ABI  ·  priority scheduler for multiple workloads  ·  process isolation", 18, "#ffffff", 700)
text(64, 1858, "BACKENDS", 16, "#334155", 700, "start")
for i, name in enumerate(["TFLite", "ONNX Runtime", "OpenVINO", "RKNN", "llama.cpp", "whisper.cpp", "eSpeak NG"]):
    box(64 + i * 212, 1868, 200, 42, name, (), "blue")
text(64, 1933, "HARDWARE", 16, "#334155", 700, "start")
for i, name in enumerate(["Raspberry Pi 4", "Jetson Nano", "Rockchip RK3588", "x86 embedded", "CPU · GPU · NPU"]):
    box(64 + i * 298, 1942, 280, 38, name, (), "slate")

# ---------------------------------------------------------------- 6 observability
panel(2020, 120, 6, "OBSERVABILITY", "every decision is visible", "green")
for i, name in enumerate(["arise-status", "Prometheus metrics", "JSONL diagnostics", "Event callbacks"]):
    box(64 + i * 376, 2075, 344, 48, name, (), "green")

# ---------------------------------------------------------------- links between layers
arrow([(171, 320), (171, 418)], "blue", width=5)
arrow([(1440, 510), (1440, 615), (480, 615), (480, 686), (230, 686), (230, 698)], "green", width=4)
arrow([(171, 1320), (171, 1423)], "red", True, 4)

markers = "".join(
    f'<marker id="a-{name}" viewBox="0 0 10 10" refX="8.5" refY="5" markerWidth="11" markerHeight="11" '
    f'markerUnits="userSpaceOnUse" orient="auto"><path d="M0,0 L10,5 L0,10 z" fill="{strong}"/></marker>'
    for name, (strong, _) in C.items())
OUT.write_text(
    f'<svg xmlns="http://www.w3.org/2000/svg" width="{W}" height="{H}" viewBox="0 0 {W} {H}" '
    'font-family="Segoe UI, Helvetica, Arial, sans-serif" role="img" '
    'aria-label="ARISE engineering architecture flow chart">'
    f'<defs>{markers}<filter id="shadow" x="-10%" y="-10%" width="120%" height="130%">'
    '<feDropShadow dx="0" dy="2" stdDeviation="3" flood-opacity="0.12"/></filter></defs>'
    + "".join(parts) + "</svg>\n")
print(OUT)
