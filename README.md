# ARISE

ARISE is the Adaptive Runtime for Inference Service Continuity at the Edge. This repository currently provides the production-oriented C++20 project foundation; runtime and inference behavior are intentionally outside this initial scope.

## Prerequisites

Ubuntu 24.04 with CMake 3.28+, a C++20 compiler, and optionally `libgtest-dev`, `clang-format`, `clang-tidy`, and Doxygen. The foundation supports Raspberry Pi 4 through standard Linux ARM64 or ARMv7 toolchains.

## Build

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

When GoogleTest is not installed, configure with `-DARISE_FETCH_GTEST=ON` to obtain it, or install the Ubuntu package. Quality tools are optional: use `cmake --build build --target format-check`, `-DARISE_ENABLE_CLANG_TIDY=ON`, and `cmake --build build --target docs` when available.

## Install and package

```bash
cmake --install build --prefix /usr/local
cpack --config build/CPackConfig.cmake
```

The `arised` executable and a hardened systemd unit are installed. Enable it with `systemctl enable --now arised` after installation.

## Layout

- `include/`: public C++ API headers.
- `src/`: daemon executable entry point.
- `tests/`: GoogleTest-based checks.
- `cmake/`: reusable build, dependency, tooling, docs, and packaging modules.
- `configs/`, `systemd/`: deployment assets.
- `docs/`, `examples/`, `third_party/`, `scripts/`: project guidance and operational tooling.
