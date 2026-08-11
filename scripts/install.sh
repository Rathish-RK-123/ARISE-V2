#!/usr/bin/env bash
# ARISE Zero-Touch Installer
# Distro-agnostic script to install and enable the ARISE edge daemon.

set -euo pipefail

# Require root
if [ "$EUID" -ne 0 ]; then
  echo "Please run as root"
  exit 1
fi

echo "Installing ARISE..."

# Determine installation paths (if running from source or extracted archive)
BIN_DIR="/usr/local/sbin"
CONF_DIR="/etc/arise"
LIB_DIR="/var/lib/arise"
LOG_DIR="/var/log/arise"

mkdir -p "$BIN_DIR"
mkdir -p "$CONF_DIR"
mkdir -p "$LIB_DIR"
mkdir -p "$LOG_DIR"

# Set permissions
chmod 755 "$LIB_DIR" "$LOG_DIR"
chmod 755 "$CONF_DIR"

# Install daemon (assuming we are in the extraction directory or build directory)
if [ -f "./arised" ]; then
    cp ./arised "$BIN_DIR/"
    chmod 755 "$BIN_DIR/arised"
elif [ -f "../build/arised" ]; then
    cp ../build/arised "$BIN_DIR/"
    chmod 755 "$BIN_DIR/arised"
else
    echo "Warning: arised binary not found in current directory. Ensure it is placed in $BIN_DIR."
fi

# Deploy default configs if they don't exist
if [ ! -f "$CONF_DIR/arise.env" ]; then
    if [ -f "configs/arise.env" ]; then
        cp configs/arise.env "$CONF_DIR/arise.env"
    else
        echo "# ARISE Environment Variables" > "$CONF_DIR/arise.env"
    fi
    chmod 644 "$CONF_DIR/arise.env"
fi

if [ ! -f "$CONF_DIR/arise.yaml" ]; then
    if [ -f "configs/arise.yaml" ]; then
        cp configs/arise.yaml "$CONF_DIR/arise.yaml"
    fi
fi

# Init system detection and setup
if [ -d /run/systemd/system ] || command -v systemctl >/dev/null 2>&1; then
    echo "Detected systemd."
    if [ -f "systemd/arised.service" ]; then
        cp systemd/arised.service /etc/systemd/system/
    elif [ -f "arised.service" ]; then
        cp arised.service /etc/systemd/system/
    elif [ -f "../build/systemd/arised.service" ]; then
        cp ../build/systemd/arised.service /etc/systemd/system/
    else
        echo "Warning: arised.service not found."
    fi
    systemctl daemon-reload
    systemctl enable arised.service
    systemctl restart arised.service
    echo "ARISE systemd service installed and enabled."

elif command -v rc-update >/dev/null 2>&1 || [ -f /sbin/openrc-run ]; then
    echo "Detected OpenRC."
    if [ -f "init/arised.openrc" ]; then
        cp init/arised.openrc /etc/init.d/arised
    elif [ -f "scripts/init/arised.openrc" ]; then
        cp scripts/init/arised.openrc /etc/init.d/arised
    else
        echo "Warning: arised.openrc not found."
    fi
    chmod 755 /etc/init.d/arised
    rc-update add arised default
    /etc/init.d/arised restart
    echo "ARISE OpenRC service installed and enabled."

elif [ -d /etc/init.d ]; then
    echo "Detected SysVinit."
    if [ -f "init/arised.sysv" ]; then
        cp init/arised.sysv /etc/init.d/arised
    elif [ -f "scripts/init/arised.sysv" ]; then
        cp scripts/init/arised.sysv /etc/init.d/arised
    else
        echo "Warning: arised.sysv not found."
    fi
    chmod 755 /etc/init.d/arised
    if command -v update-rc.d >/dev/null 2>&1; then
        update-rc.d arised defaults
    elif command -v chkconfig >/dev/null 2>&1; then
        chkconfig --add arised
    fi
    /etc/init.d/arised restart
    echo "ARISE SysVinit service installed and enabled."
else
    echo "Error: Unknown init system. Cannot enable auto-start."
    exit 1
fi

echo "ARISE deployment complete."
