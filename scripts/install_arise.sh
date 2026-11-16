#!/bin/sh
# ARISE VERSION 2 Production Installer Script
# Supports non-interactive install, upgrade, uninstall, status.

set -e

ACTION="${1:-install}"
PREFIX="${PREFIX:-/usr}"
SYSCONFDIR="${SYSCONFDIR:-/etc}"
LOCALSTATEDIR="${LOCALSTATEDIR:-/var}"

detect_arch() {
    ARCH=$(uname -m)
    case "$ARCH" in
        x86_64|amd64)
            SYSTEM_ARCH="x86_64"
            PACKAGE_ARCH="amd64"
            ;;
        aarch64|arm64)
            SYSTEM_ARCH="aarch64"
            PACKAGE_ARCH="arm64"
            ;;
        *)
            echo "ERROR: Unsupported architecture '$ARCH'. ARISE requires x86_64 or aarch64." >&2
            exit 1
            ;;
    esac
}

detect_distro() {
    if [ -f /etc/os-release ]; then
        . /etc/os-release
        DISTRO_ID="$ID"
        DISTRO_LIKE="$ID_LIKE"
    else
        DISTRO_ID="generic"
        DISTRO_LIKE="generic"
    fi

    if command -v dpkg >/dev/null 2>&1; then
        PKG_TYPE="deb"
    elif command -v rpm >/dev/null 2>&1; then
        PKG_TYPE="rpm"
    else
        PKG_TYPE="tarball"
    fi
}

create_arise_user() {
    if ! getent group arise >/dev/null 2>&1; then
        groupadd -r arise 2>/dev/null || true
    fi

    if ! getent passwd arise >/dev/null 2>&1; then
        useradd -r -g arise -d /var/lib/arise -s /usr/sbin/nologin -c "ARISE Edge AI Daemon User" arise 2>/dev/null || true
    fi
}

do_install() {
    echo "=== ARISE VERSION 2 Installation ==="
    detect_arch
    detect_distro
    echo "Architecture: $SYSTEM_ARCH ($PACKAGE_ARCH)"
    echo "Distribution: $DISTRO_ID (Package mode: $PKG_TYPE)"

    create_arise_user

    mkdir -p "${SYSCONFDIR}/arise" \
             "${LOCALSTATEDIR}/lib/arise/models" \
             "${LOCALSTATEDIR}/lib/arise/data" \
             "${LOCALSTATEDIR}/log/arise" \
             "/run/arise"

    chown -R arise:arise "${LOCALSTATEDIR}/lib/arise" "${LOCALSTATEDIR}/log/arise" "/run/arise" 2>/dev/null || true
    chmod 0755 "${LOCALSTATEDIR}/lib/arise" "${LOCALSTATEDIR}/log/arise" "/run/arise" 2>/dev/null || true
    chown root:arise "${SYSCONFDIR}/arise" 2>/dev/null || true
    chmod 0750 "${SYSCONFDIR}/arise" 2>/dev/null || true
    for config in "${SYSCONFDIR}/arise/arise.env" "${SYSCONFDIR}/arise/arise.yaml"; do
        if [ -f "$config" ]; then
            chown root:arise "$config" 2>/dev/null || true
            chmod 0640 "$config" 2>/dev/null || true
        fi
    done

    echo "ARISE production directories prepared successfully."

    if [ -d /run/systemd/system ]; then
        systemctl daemon-reload || true
        echo "Systemd configuration reloaded."
    fi

    echo "ARISE installation completed successfully."
}

do_upgrade() {
    echo "=== ARISE VERSION 2 Upgrade ==="
    echo "Preserving existing configuration files in ${SYSCONFDIR}/arise..."
    do_install
    if [ -d /run/systemd/system ] && systemctl is-active --quiet arised; then
        systemctl restart arised || true
        echo "ARISE daemon restarted following upgrade."
    fi
}

do_uninstall() {
    echo "=== ARISE VERSION 2 Uninstall ==="
    if [ -d /run/systemd/system ]; then
        systemctl stop arised 2>/dev/null || true
        systemctl disable arised 2>/dev/null || true
    fi

    echo "Removing ARISE binaries and runtime state..."
    rm -f "${PREFIX}/sbin/arised" "${PREFIX}/bin/arise-status" "${PREFIX}/sbin/arise-arbiterd"
    rm -rf "${PREFIX}/lib/arise" "${LOCALSTATEDIR}/log/arise" "/run/arise"

    echo "NOTE: User configurations in ${SYSCONFDIR}/arise and models in ${LOCALSTATEDIR}/lib/arise/models were PRESERVED."
    echo "To purge configuration and models completely, run: rm -rf ${SYSCONFDIR}/arise ${LOCALSTATEDIR}/lib/arise"
}

do_status() {
    echo "=== ARISE VERSION 2 Status ==="
    detect_arch
    detect_distro
    echo "System Architecture : $SYSTEM_ARCH"
    echo "Distribution ID     : $DISTRO_ID"
    if command -v arise-status >/dev/null 2>&1; then
        arise-status
    elif [ -f "/run/arise/status.json" ]; then
        cat /run/arise/status.json
    else
        echo "ARISE daemon is not running or status file /run/arise/status.json does not exist."
    fi
}

case "$ACTION" in
    install)
        do_install
        ;;
    upgrade)
        do_upgrade
        ;;
    uninstall)
        do_uninstall
        ;;
    status)
        do_status
        ;;
    *)
        echo "Usage: $0 {install|upgrade|uninstall|status}" >&2
        exit 1
        ;;
esac
