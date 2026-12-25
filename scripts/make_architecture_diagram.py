#!/usr/bin/env python3
"""Writes the two ARISE engineering drawings (target design):

    docs/assets/arise-architecture.svg    layered system architecture
    docs/assets/arise-execution-flow.svg  execution flow chart

Standard library only. Edit this file and rerun it to change the drawings.
"""
from html import escape
from pathlib import Path

ASSETS = Path(__file__).resolve().parent.parent / "docs/assets"

# Flat palette: black, white, greys, teal blue, pale green, pale red.
INK, WHITE = "#111111", "#ffffff"
GREY_D, GREY_M, GREY_L = "#555555", "#b5b5b5", "#eeeeee"
TEAL, GREEN, RED = "#1f6f8b", "#dcead9", "#f2dada"
SANS = "Helvetica, Arial, sans-serif"
MONO = "DejaVu Sans Mono, Menlo, Consolas, monospace"


class Sheet:
    def __init__(self, width, height):
        self.w, self.h, self.parts = width, height, []
        self.rect(0, 0, width, height, WHITE, "none")
        self.rect(14, 14, width - 28, height - 28, "none", INK, 1.5)

    def rect(self, x, y, w, h, fill=WHITE, stroke=INK, width=1.4, dash=None, radius=0):
        d = f' stroke-dasharray="{dash}"' if dash else ""
        self.parts.append(f'<rect x="{x}" y="{y}" width="{w}" height="{h}" rx="{radius}" fill="{fill}" '
                          f'stroke="{stroke}" stroke-width="{width}"{d}/>')

    def text(self, x, y, value, size=17, colour=INK, bold=False, anchor="middle", mono=False, turn=False):
        t = f' transform="rotate(-90 {x} {y})"' if turn else ""
        self.parts.append(f'<text x="{x}" y="{y}" font-family="{MONO if mono else SANS}" font-size="{size}" '
                          f'fill="{colour}" font-weight="{700 if bold else 400}" text-anchor="{anchor}"{t}>'
                          f'{escape(value)}</text>')

    def lines(self, cx, cy, title, subs, colour=INK, sub_colour=GREY_D, size=18):
        top = cy - len(subs) * 10 + 6
        self.text(cx, top, title, size, colour, True)
        for i, sub in enumerate(subs):
            self.text(cx, top + 22 + i * 20, sub, 14, sub_colour, mono=True)

    def box(self, x, y, w, h, title, subs=(), fill=WHITE, stroke=INK, size=18):
        dark = fill == TEAL
        self.rect(x, y, w, h, fill, stroke)
        self.lines(x + w / 2, y + h / 2, title, subs, WHITE if dark else INK,
                   WHITE if dark else GREY_D, size)

    def terminator(self, cx, y, w, h, title, fill=WHITE):
        self.rect(cx - w / 2, y, w, h, fill, INK, radius=h / 2)
        self.text(cx, y + h / 2 + 6, title, 17, INK, True)

    def data(self, cx, y, w, h, title, subs=()):
        x, k = cx - w / 2, 22
        self.parts.append(f'<polygon points="{x + k},{y} {x + w + k},{y} {x + w - k},{y + h} {x - k},{y + h}" '
                          f'fill="{WHITE}" stroke="{INK}" stroke-width="1.4"/>')
        self.lines(cx, y + h / 2, title, subs)

    def diamond(self, cx, cy, w, h, rows, fill=WHITE):
        self.parts.append(f'<polygon points="{cx},{cy - h / 2} {cx + w / 2},{cy} {cx},{cy + h / 2} '
                          f'{cx - w / 2},{cy}" fill="{fill}" stroke="{INK}" stroke-width="1.4"/>')
        for i, row in enumerate(rows):
            self.text(cx, cy + 6 + (i - (len(rows) - 1) / 2) * 20, row, 16, INK, True)

    def arrow(self, points, colour=INK, dash=None, head=True):
        path = "M" + " L".join(f"{x},{y}" for x, y in points)
        d = f' stroke-dasharray="{dash}"' if dash else ""
        m = f' marker-end="url(#{"t" if colour == TEAL else "k"})"' if head else ""
        self.parts.append(f'<path d="{path}" fill="none" stroke="{colour}" stroke-width="1.6"{d}{m}/>')

    def note(self, x, y, value, anchor="middle"):
        w = len(value) * 8.5 + 10
        left = {"middle": x - w / 2, "start": x - 5, "end": x - w + 5}[anchor]
        self.rect(left, y - 15, w, 21, WHITE, "none")
        self.text(x, y, value, 14, INK, False, anchor, True)

    def title_block(self, name, number):
        x, y = self.w - 474, self.h - 96
        self.rect(x, y, 460, 82, WHITE, INK, 1.5)
        self.arrow([(x, y + 40), (x + 460, y + 40)], head=False)
        self.arrow([(x + 340, y + 40), (x + 340, y + 82)], head=False)
        self.text(x + 14, y + 27, f"ARISE  |  {name}", 18, INK, True, "start")
        self.text(x + 14, y + 66, "Target design, not the current build", 14, GREY_D, False, "start", True)
        self.text(x + 400, y + 66, f"SHEET {number}/2", 14, INK, True, mono=True)

    def save(self, name, label):
        markers = "".join(
            f'<marker id="{i}" viewBox="0 0 10 10" refX="9" refY="5" markerWidth="10" markerHeight="10" '
            f'markerUnits="userSpaceOnUse" orient="auto"><path d="M0,1 L10,5 L0,9 z" fill="{c}"/></marker>'
            for i, c in (("k", INK), ("t", TEAL)))
        (ASSETS / name).write_text(
            f'<svg xmlns="http://www.w3.org/2000/svg" width="{self.w}" height="{self.h}" '
            f'viewBox="0 0 {self.w} {self.h}" role="img" aria-label="{escape(label)}">'
            f'<defs>{markers}</defs>' + "".join(self.parts) + "</svg>\n")


def architecture():
    s = Sheet(1600, 1390)
    s.text(44, 62, "SYSTEM ARCHITECTURE", 28, INK, True, "start")
    s.text(44, 88, "Adaptive Runtime for Inference Service Continuity at the Edge", 16, GREY_D, False, "start")

    def layer(y, h, name, fill=WHITE, stroke=INK, width=1.4):
        s.rect(96, y, 1460, h, fill, stroke, width)
        s.rect(44, y, 52, h, TEAL if stroke == TEAL else INK, stroke, width)
        s.text(76, y + h / 2, name, 14, WHITE, True, mono=True, turn=True)

    def row(y, h, items, fill=WHITE, x0=116, x1=1536, gap=16, size=17):
        w = (x1 - x0 - gap * (len(items) - 1)) / len(items)
        for i, (title, *subs) in enumerate(items):
            s.box(x0 + i * (w + gap), y, w, h, title, subs, fill, size=size)

    layer(112, 130, "WORKLOADS", GREY_L)
    row(140, 74, [("Vision", "detect, classify"), ("LLM", "assistant"), ("Speech", "ASR, TTS"),
                  ("NLP", "text"), ("Time series", "anomaly"), ("Robotics", "ROS 2"), ("RL", "policy")])

    s.rect(96, 266, 1460, 44, WHITE, TEAL, 2)
    s.text(826, 294, "PLUGIN / ADAPTER INTERFACE   stable C ABI, one adapter per execution engine", 15, TEAL, True,
           mono=True)

    layer(336, 560, "ARISE RUNTIME", WHITE, TEAL, 2.2)
    xs, bw = [126, 484, 842, 1200], 320
    groups = [(352, "CONTROL"), (532, "ADAPTATION LOOP"), (712, "SUPERVISION")]
    for y, name in groups:
        s.text(126, y + 14, name, 13, GREY_D, True, "start", True)
    control = [("Lifecycle manager", "discovered, armed,", "active, recovery"),
               ("Workload registry", "contract, model,", "backend, policy"),
               ("Policy engine", "limits, priority,", "degradation order"),
               ("Scheduler", "priority, deadline,", "CPU / GPU selection")]
    loop = [("Telemetry collector", "CPU, RAM, temp,", "latency, health"),
            ("Predictor", "thermal and resource", "forecasts"),
            ("Adaptation controller", "model, rate, size,", "backend"),
            ("Resource manager", "cgroup limits,", "affinity")]
    guard = [("Plugin manager", "discovery, version,", "signature check"),
             ("Worker supervisor", "isolated processes,", "health checks, timeouts"),
             ("Recovery manager", "diagnose, restart,", "verify, degrade")]
    for x, (title, *subs) in zip(xs, control):
        s.box(x, 376, bw, 108, title, subs)
    for x, (title, *subs) in zip(xs, loop):
        s.box(x, 556, bw, 108, title, subs)
    for x, (title, *subs) in zip(xs, guard):
        s.box(x, 736, bw, 108, title, subs)
    s.box(xs[3], 736, bw, 108, "Safety monitor", ("independent thread,", "hard trip, watchdog"), RED)
    for i in range(2):
        s.arrow([(xs[i] + bw, 430), (xs[i + 1], 430)])
    for i in range(3):
        s.arrow([(xs[i] + bw, 610), (xs[i + 1], 610)])
    s.arrow([(xs[0] + bw, 790), (xs[1], 790)])
    s.arrow([(804, 790), (842, 790)])
    s.arrow([(1002, 484), (1002, 554)])
    s.arrow([(1360, 484), (1360, 554)])
    s.text(826, 878, "Data moves left to right; policy decisions move downward.", 14, GREY_D, mono=True)

    layer(922, 108, "ENGINES", GREY_L)
    row(944, 64, [("ONNX Runtime",), ("llama.cpp",), ("whisper.cpp",), ("eSpeak NG",), ("TFLite",),
                  ("OpenVINO",), ("RKNN",)])
    layer(1056, 108, "LINUX", GREY_L)
    row(1078, 64, [("processes", "POSIX"), ("cgroup v2", "cpu, memory"), ("/proc  /sys", "telemetry"),
                   ("signals", "control"), ("DRM", "devices"), ("systemd", "service")])
    layer(1190, 90, "HARDWARE", GREY_M)
    row(1208, 54, [("CPU",), ("GPU / NPU",), ("RAM",), ("Thermal sensors",), ("Power monitor",),
                   ("Model storage",)])
    for top, bottom in ((242, 266), (310, 336), (896, 922), (1030, 1056), (1164, 1190)):
        s.arrow([(826, top), (826, bottom)])

    for x, fill, name in ((44, TEAL, "ARISE boundary"), (260, GREY_L, "platform, not part of ARISE"),
                          (600, RED, "safety path")):
        s.rect(x, 1322, 26, 18, fill)
        s.text(x + 36, 1336, name, 14, INK, False, "start", True)
    s.title_block("System architecture", 1)
    s.save("arise-architecture.svg", "ARISE layered system architecture: workloads, plugin interface, "
           "runtime modules, execution engines, Linux and hardware")


def execution_flow():
    s = Sheet(1600, 2420)
    s.text(44, 62, "EXECUTION FLOW", 28, INK, True, "start")
    s.text(44, 88, "From device boot to workload release, with adaptation and recovery", 16, GREY_D, False, "start")
    cx, left, w = 640, 420, 440

    s.terminator(cx, 120, 300, 46, "Linux device boots")
    s.box(left, 196, w, 66, "Start ARISE daemon", ("manual or systemd",))
    s.box(left, 292, w, 66, "Inspect hardware and kernel", ("CPU, RAM, sensors, accelerators",))
    s.data(cx, 388, 420, 66, "Register workloads", ("contracts, plugins, policies",))
    s.box(left, 488, w, 72, "ARMED", ("validated, no resources held",), GREEN)
    s.diamond(cx, 640, 330, 100, ["Activation", "requested?"])
    s.diamond(cx, 790, 330, 120, ["Model and", "prerequisites", "present?"])
    s.diamond(cx, 960, 360, 130, ["Compatible GPU or", "NPU backend with", "enough memory?"])
    s.box(1020, 930, 320, 60, "Select accelerator", ("lowest-cost device",))
    s.box(left + 80, 1070, 280, 60, "Select CPU", ("default backend",))
    s.box(left, 1170, w, 78, "Prepare execution", ("start worker, apply limits, load model",))
    s.box(left, 1290, w, 78, "ACTIVE: run inference", ("isolated worker process",), GREEN)
    s.box(left, 1408, w, 60, "Deliver output to application")
    s.data(cx, 1508, 420, 66, "Collect telemetry", ("temperature, load, latency, health",))
    s.diamond(cx, 1670, 340, 110, ["Hard limit or", "watchdog trip?"], RED)
    s.diamond(cx, 1830, 340, 110, ["Worker crashed,", "hung or over", "memory?"])
    s.diamond(cx, 1990, 340, 110, ["Contract", "at risk?"])
    s.diamond(cx, 2150, 340, 110, ["Deactivation", "requested?"])
    s.box(left, 2250, w, 66, "Stop worker and release", ("memory, devices, limits",))

    for a, b in ((166, 196), (262, 292), (358, 388), (454, 488), (560, 590), (690, 730), (850, 895),
                 (1025, 1070), (1130, 1170), (1248, 1290), (1368, 1408), (1468, 1508), (1574, 1615),
                 (1725, 1775), (1885, 1935), (2045, 2095), (2205, 2250)):
        s.arrow([(cx, a), (cx, b)])
    for y, value in ((716, "yes"), (877, "yes"), (1052, "no"), (1755, "no"), (1915, "no"), (2075, "no"),
                     (2232, "yes")):
        s.note(cx + 14, y, value, "start")

    # waiting and rejection
    s.arrow([(805, 640), (900, 640), (900, 524), (862, 524)])
    s.note(850, 632, "no")
    s.box(1020, 760, 320, 60, "Reject activation", ("report the reason",), RED)
    s.arrow([(805, 790), (1018, 790)])
    s.note(912, 782, "no")
    s.arrow([(1180, 760), (1180, 508), (862, 508)])
    s.note(cx + 14, 582, "SIGUSR1 / API", "start")
    # accelerator branch
    s.arrow([(820, 960), (1018, 960)])
    s.note(920, 952, "yes")
    s.arrow([(1180, 990), (1180, 1209), (862, 1209)])

    # safety
    s.terminator(1180, 1643, 320, 54, "SAFE SHUTDOWN, exit 100", RED)
    s.arrow([(810, 1670), (1018, 1670)])
    s.note(915, 1662, "yes")

    # recovery
    s.rect(990, 1750, 400, 484, "none", GREY_D, 1.2, "7 5")
    s.text(1008, 1772, "RECOVERY", 13, GREY_D, True, "start", True)
    s.box(1030, 1800, 320, 60, "Terminate the worker", ("keep the evidence",), RED)
    s.box(1030, 1900, 320, 60, "Start a new worker", ("bounded retries",))
    s.box(1030, 2000, 320, 60, "Reload the model")
    s.diamond(1190, 2150, 260, 110, ["Verified by", "inference?"])
    s.arrow([(810, 1830), (1028, 1830)])
    s.note(915, 1822, "yes")
    s.arrow([(1190, 1860), (1190, 1898)])
    s.arrow([(1190, 1960), (1190, 1998)])
    s.arrow([(1190, 2060), (1190, 2095)])
    s.arrow([(1320, 2150), (1430, 2150), (1430, 1329), (862, 1329)], TEAL)
    s.note(1372, 2142, "yes")
    s.box(1030, 2250, 320, 66, "DEGRADED", ("release, stay ARMED",), RED)
    s.arrow([(1190, 2205), (1190, 2248)])
    s.note(1204, 2222, "no", "start")
    s.arrow([(1350, 2283), (1530, 2283), (1530, 488 - 14), (700, 488 - 14), (700, 486)])

    # adaptation and loops
    s.box(120, 1930, 280, 120, "Adapt", ("lighter model", "lower rate / size", "other backend"))
    s.arrow([(470, 1990), (402, 1990)])
    s.note(436, 1982, "yes")
    s.arrow([(120, 1990), (90, 1990), (90, 1329), (418, 1329)], TEAL)
    s.arrow([(470, 2150), (90, 2150), (90, 1990)], TEAL, head=False)
    s.note(440, 2142, "no")
    s.note(104, 1315, "control loop", "start")
    s.arrow([(420, 2283), (52, 2283), (52, 524), (418, 524)])
    s.note(66, 510, "return to ARMED", "start")

    s.title_block("Execution flow", 2)
    s.save("arise-execution-flow.svg", "ARISE execution flow chart: boot, registration, activation, inference, "
           "safety check, recovery, adaptation and release")


if __name__ == "__main__":
    architecture()
    execution_flow()
