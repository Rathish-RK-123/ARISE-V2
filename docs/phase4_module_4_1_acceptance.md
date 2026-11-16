# ARISE VERSION 2 — Phase 4.1 Production Daemon & Installation Foundation Acceptance Document

## 1. Overview
Phase 4.1 establishes the production daemon architecture and standard Linux installation layout for ARISE VERSION 2. The daemon (`arised`), status CLI (`arise-status`), resource arbiter (`arise-arbiterd`), shared workload plugins (`arise_plugin_*.so`), configuration assets, systemd units, and model assets now follow standard Linux Filesystem Hierarchy Standard (FHS) conventions using `CMAKE_INSTALL_PREFIX` and environment overrides.

## 2. Linux FHS Production Installation Layout
- **Executables (`arised`, `arise-status`, `arise-arbiterd`)**: `${CMAKE_INSTALL_SBINDIR}` (`/usr/sbin` or `/usr/bin`)
- **Dynamic C-ABI Plugins (`arise_plugin_*.so`)**: `${CMAKE_INSTALL_LIBDIR}/arise/plugins` (e.g. `/usr/lib/arise/plugins`)
- **System Configuration (`arise.yaml`, `arise.env`)**: `${CMAKE_INSTALL_SYSCONFDIR}/arise` (`/etc/arise`)
- **Model Assets & Persistent Data**: `${CMAKE_INSTALL_LOCALSTATEDIR}/lib/arise/models` (`/var/lib/arise/models`)
- **Runtime State (`status.json`, `last_exit_code`)**: `/run/arise` (`ARISE_RUN_DIR`, fallback `/tmp/arise`)
- **Systemd Unit & Slice Files**: `${CMAKE_INSTALL_LIBDIR}/systemd/system/arised.service`, `${CMAKE_INSTALL_LIBDIR}/systemd/system/arise.slice`
- **System User Configuration**: `${CMAKE_INSTALL_LIBDIR}/sysusers.d/arise.conf`

## 3. Path Precedence Resolution
All asset resolution across `main.cpp`, `model_resolver.hpp`, `plugin_manager.cpp`, and `cli_status.cpp` enforces deterministic precedence:
1. **Explicit Configuration / Command Line Argument**: High-priority user option (`argv[1]` or contract `path`).
2. **Environment Overrides**:
   - `ARISE_CONFIG_FILE` / `ARISE_CONFIG_DIR`
   - `ARISE_PLUGIN_DIR`
   - `ARISE_MODEL_DIR`
   - `ARISE_RUN_DIR`
   - `ARISE_WORKLOAD_INPUT_CONFIG` / `ARISE_OBSERVATION_DATA_PATH`
3. **Compile-Time Installed Defaults**: Defined via CMake macros (`ARISE_DEFAULT_CONFIG_DIR`, `ARISE_DEFAULT_PLUGIN_DIR`, `ARISE_DEFAULT_MODEL_DIR`, `ARISE_DEFAULT_RUN_DIR`).
4. **Development Fallbacks**: Local relative paths (`./configs`, `./build`, `./models`) if available.
5. **Clear Error Reporting**: Descriptive error trace listing all searched candidate paths on failure.

## 4. Verification Results
- **Isolated Installation Test**: Installed to `/tmp/arise-install-test` via `cmake --install build --prefix /tmp/arise-install-test`. All binaries, shared plugins, configuration files, systemd units, and model directories installed cleanly.
- **CTest Suite Verification**: **134/134 CTest Passed (100% PASS)** including dedicated `arise_production_foundation_test`.
- **Systemd Service Hardening**: `User=arise`, `Group=arise`, `Delegate=yes`, `DelegateSubgroup=main`, `NoNewPrivileges=yes`, `ProtectSystem=strict`, `ProtectHome=yes`, `ReadWritePaths=/var/lib/arise /var/log/arise /run/arise`.
- **Frozen Core Integrity**: `src/fsm.cpp/hpp`, `src/safety.cpp/hpp`, `src/policy_engine.cpp/hpp`, `src/telemetry.cpp/hpp`, `src/contract.cpp/hpp`, `include/arise/wal/workload_plugin.hpp` remain **UNMUTATED (0 changes)**.
