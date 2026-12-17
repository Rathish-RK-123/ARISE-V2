#!/usr/bin/env python3
"""Regenerate docs/assets/arise-workflow.gif (needs Pillow and DejaVu fonts)."""
from pathlib import Path
from PIL import Image, ImageDraw, ImageFont

W, H = 960, 540
BG, PANEL, EDGE = (13, 17, 23), (22, 27, 34), (48, 54, 61)
TEXT, MUTED = (230, 237, 243), (139, 148, 158)
CYAN, AMBER, GREEN = (57, 197, 207), (210, 153, 34), (63, 185, 80)
FONTS = "/usr/share/fonts/truetype/dejavu/"

def font(size, bold=False):
    return ImageFont.truetype(FONTS + ("DejaVuSans-Bold.ttf" if bold else "DejaVuSans.ttf"), size)

BW, BH = 260, 112
# (x, y, title, detail lines, accent, caption)
STEPS = [
    (40, 110, "AI workload", ["plugin + model", "starts ARMED; runs when activated"], CYAN,
     "1. An activated workload enters ARISE and starts inferring."),
    (350, 110, "Telemetry & health", ["CPU temperature, frequency", "sensor plausibility check"], CYAN,
     "2. Telemetry is sampled and the temperature sensor is checked."),
    (660, 110, "Risk assessment", ["thermal limit crossed?", "sensor untrustworthy?"], AMBER,
     "3. A thermal risk or a temperature-sensor fault is detected."),
    (660, 330, "PolicyEngine", ["selects the adaptation", "for the current state"], AMBER,
     "4. PolicyEngine selects an adaptation."),
    (350, 330, "Runtime action", ["lower inference rate", "notify the plugin"], AMBER,
     "5. The runtime lowers the workload's inference rate."),
    (40, 330, "Recovery", ["cooled below recovery point", "rate restored"], GREEN,
     "6. After cooling, the rate is restored and inference continues."),
]
# Arrow i leads out of step i; the last one closes the loop back to monitoring.
PATHS = [[(300, 166), (350, 166)], [(610, 166), (660, 166)], [(790, 222), (790, 330)],
         [(660, 386), (610, 386)], [(350, 386), (300, 386)],
         [(170, 330), (170, 270), (480, 270), (480, 222)]]

def blend(a, b, t):
    return tuple(round(x + (y - x) * t) for x, y in zip(a, b))

def point(path, t):
    lengths = [abs(b[0] - a[0]) + abs(b[1] - a[1]) for a, b in zip(path, path[1:])]
    distance = t * sum(lengths)
    for (a, b), length in zip(zip(path, path[1:]), lengths):
        if distance <= length:
            return (a[0] + (b[0] - a[0]) * distance / length, a[1] + (b[1] - a[1]) * distance / length)
        distance -= length
    return path[-1]

def arrow(d, path, colour):
    d.line(path, fill=colour, width=3)
    (ax, ay), (bx, by) = path[-2], path[-1]
    dx, dy = (bx > ax) - (bx < ax), (by > ay) - (by < ay)
    d.polygon([(bx, by), (bx - 10 * dx - 6 * dy, by - 10 * dy - 6 * dx),
               (bx - 10 * dx + 6 * dy, by - 10 * dy + 6 * dx)], fill=colour)

def frame(active, glow, travel=None):
    image = Image.new("RGB", (W, H), BG)
    d = ImageDraw.Draw(image)
    d.text((40, 30), "ARISE", font=font(34, True), fill=CYAN)
    d.text((182, 42), "Adaptive Runtime for Inference Service Continuity", font=font(18), fill=MUTED)
    for i, path in enumerate(PATHS):
        arrow(d, path, STEPS[active][4] if i == active and travel is not None else EDGE)
    for i, (x, y, title, detail, accent, _) in enumerate(STEPS):
        level = glow if i == active else 0.0
        d.rounded_rectangle([x, y, x + BW, y + BH], 12, fill=blend(PANEL, accent, 0.14 * level),
                            outline=blend(EDGE, accent, level), width=3)
        d.text((x + BW / 2, y + 28), title, font=font(20, True), fill=blend(TEXT, accent, level), anchor="mm")
        for row, line in enumerate(detail):
            d.text((x + BW / 2, y + 62 + 24 * row), line, font=font(14), fill=blend(MUTED, TEXT, level), anchor="mm")
    if travel is not None:
        px, py = point(PATHS[active], travel)
        d.ellipse([px - 8, py - 8, px + 8, py + 8], fill=STEPS[active][4])
    d.text((W / 2, 484), STEPS[active][5], font=font(18), fill=TEXT, anchor="mm")
    d.text((W / 2, 518), "Illustration of the control flow, not a recording or a benchmark.",
           font=font(13), fill=MUTED, anchor="mm")
    return image

def main():
    frames, durations = [], []
    for i in range(len(STEPS)):
        for glow in (0.35, 0.7):
            frames.append(frame(i, glow)); durations.append(90)
        frames.append(frame(i, 1.0)); durations.append(1400)
        for step in range(1, 9):
            frames.append(frame(i, 1.0, step / 8)); durations.append(70)
    # One shared palette avoids colour flicker between frames.
    swatch = Image.new("RGB", (W, H * len(STEPS)))
    for i in range(len(STEPS)):
        swatch.paste(frame(i, 1.0, 0.5), (0, H * i))
    palette = swatch.quantize(colors=96, dither=Image.Dither.NONE)
    out = [f.quantize(palette=palette, dither=Image.Dither.NONE) for f in frames]
    target = Path(__file__).with_name("arise-workflow.gif")
    out[0].save(target, save_all=True, append_images=out[1:], duration=durations, loop=0, optimize=True, disposal=1)
    print(target, target.stat().st_size, "bytes")

if __name__ == "__main__":
    main()
