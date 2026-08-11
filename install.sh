#!/usr/bin/env bash
set -e

echo "=== Installing ARISE Edge Daemon & Plugin Architecture ==="

# Define directories
PREFIX="/usr/local"
BIN_DIR="${PREFIX}/bin"
ETC_DIR="/etc/arise"
PLUGIN_DIR="${ETC_DIR}/plugins"
VAR_DIR="/var/lib/arise"
RUN_DIR="/run/arise"
SYSTEMD_DIR="/etc/systemd/system"

# Ensure directories exist
mkdir -p "${BIN_DIR}"
mkdir -p "${PLUGIN_DIR}"
mkdir -p "${VAR_DIR}"
mkdir -p "${RUN_DIR}"

# Locate compiled binaries (check build or build-arm64)
BUILD_DIR="build"
if [ -d "build-arm64" ] && [ -f "build-arm64/arised" ]; then
    BUILD_DIR="build-arm64"
elif [ ! -f "build/arised" ]; then
    echo "Building ARISE binaries..."
    cmake -B build -DARISE_USE_OPENCV=OFF
    cmake --build build -j$(nproc)
fi

echo "Copying ARISE daemon executable from ${BUILD_DIR}..."
cp -f "${BUILD_DIR}/arised" "${BIN_DIR}/arised"
chmod 755 "${BIN_DIR}/arised"

if [ -f "${BUILD_DIR}/arise-status" ]; then
    cp -f "${BUILD_DIR}/arise-status" "${BIN_DIR}/arise-status"
    chmod 755 "${BIN_DIR}/arise-status"
fi

echo "Copying WAL CV plugin..."
if [ -f "${BUILD_DIR}/arise_plugin_cv.so" ]; then
    cp -f "${BUILD_DIR}/arise_plugin_cv.so" "${PLUGIN_DIR}/arise_plugin_cv.so"
    chmod 755 "${PLUGIN_DIR}/arise_plugin_cv.so"
fi

if [ -f "arise.yaml" ] && [ ! -f "${ETC_DIR}/arise.yaml" ]; then
    echo "Installing default QoS contract to ${ETC_DIR}/arise.yaml..."
    cp -f arise.yaml "${ETC_DIR}/arise.yaml"
fi

# Install systemd service if systemd is available
if command -v systemctl >/dev/null 2>&1 && [ -d "${SYSTEMD_DIR}" ]; then
    echo "Installing systemd service unit to ${SYSTEMD_DIR}/arise.service..."
    cp -f packaging/systemd/arise.service "${SYSTEMD_DIR}/arise.service"
    chmod 644 "${SYSTEMD_DIR}/arise.service"
    systemctl daemon-reload || true
    systemctl enable arise || true
    echo "ARISE systemd service installed and enabled!"
else
    echo "systemctl not found. Service unit written to packaging/systemd/arise.service."
    echo "For non-systemd distros (OpenRC/runit/sysvinit), see packaging/init_fallback_guide.md."
fi

echo "=== ARISE Installation Complete ==="
