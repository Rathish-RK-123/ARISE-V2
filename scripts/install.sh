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
CONF_DIR="/etc/arise"
LIB_DIR="/var/lib/arise"
LOG_DIR="/var/log/arise"
SCRIPT_DIR="$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)"
SOURCE_DIR="$(CDPATH= cd -- "$SCRIPT_DIR/.." && pwd)"
BUILD_DIR="${ARISE_BUILD_DIR:-$SOURCE_DIR/build}"

ensure_arise_user() {
    if ! getent group arise >/dev/null 2>&1; then
        groupadd -r arise
    fi
    if ! getent passwd arise >/dev/null 2>&1; then
        useradd -r -g arise -d /var/lib/arise -s /usr/sbin/nologin \
            -c "ARISE Edge AI Daemon User" arise
    fi
}

ensure_arise_user

install -d -o root -g arise -m 0750 "$CONF_DIR"
install -d -o arise -g arise -m 0755 "$LIB_DIR" "$LOG_DIR"

if [ ! -f "$BUILD_DIR/arised" ]; then
    cmake -S "$SOURCE_DIR" -B "$BUILD_DIR"
fi

# CMake owns the complete deployment layout: daemon, every production plugin,
# their runtime dependencies, models, fixtures, config, and canonical units.
# Preserve administrator-edited configuration across a source upgrade.
backup_dir="$(mktemp -d)"
cleanup_backup() { rm -rf "$backup_dir"; }
trap cleanup_backup EXIT
for config in arise.env arise.yaml; do
    if [ -f "$CONF_DIR/$config" ]; then
        cp -p "$CONF_DIR/$config" "$backup_dir/$config"
    fi
done
cmake --install "$BUILD_DIR"
for config in arise.env arise.yaml; do
    if [ -f "$backup_dir/$config" ]; then
        install -o root -g arise -m 0640 "$backup_dir/$config" "$CONF_DIR/$config"
    elif [ -f "$CONF_DIR/$config" ]; then
        chown root:arise "$CONF_DIR/$config"
        chmod 0640 "$CONF_DIR/$config"
    fi
done
chown -R arise:arise "$LIB_DIR" "$LOG_DIR"

# Init system detection and setup
if [ -d /run/systemd/system ] || command -v systemctl >/dev/null 2>&1; then
    echo "Detected systemd."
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
