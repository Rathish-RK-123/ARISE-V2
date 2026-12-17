# ARISE terminal branding

General ARISE identity, not tied to any board.

## Design

- ARISE wordmark, with a small processor beside it.
- Tux as the largest illustration (17 lines), an original ASCII drawing. Tux was created by Larry Ewing.
- A small soldering bench beside the penguin.
- Restrained ANSI colour: cyan wordmark, white penguin, yellow beak and feet, dimmed supporting art.
- Plain ASCII, 72 columns wide. Narrower terminals get a one-line wordmark.

## Implementation

`include/arise/branding/banner.hpp` and `src/branding/banner.cpp` form a small static library with no dependencies and no runtime code. It reads no sensor, loads no plugin and activates nothing. Tests are in `tests/banner_test.cpp`.

## Commands

| Command | Result |
|---|---|
| `./build/arise-status --banner` | Banner, version, and the daemon's last reported state |
| `./build/arised configs/arise.yaml` in a terminal | Banner once, before the normal log |
| `ARISE_BANNER=0 ./build/arised ...` | No start-up banner |
| `NO_COLOR=1` or `TERM=dumb` | No colour |

The start-up banner prints only when standard output is a terminal, so services, pipes and log files are unaffected. `arise-status` without arguments behaves as before.

## What the status rows mean

Version, architecture and compiler come from the binary. Runtime state, workload, model, adaptation, health and CPU temperature come from `status.json`, and are shown only while an `arised` process exists. Missing values are omitted. "Reported" is the age of that file.

Limits: the process check does not confirm that the running daemon wrote that particular file, and `health_state` currently stays `STARTING` (a daemon issue). Diagnostic records are not shown; read `diagnostics.jsonl`.
