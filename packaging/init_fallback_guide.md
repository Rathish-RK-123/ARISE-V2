# ARISE Non-Systemd Init Fallback Guide

For Linux distributions running OpenRC, runit, SysVinit, or s6, use the following execution configurations.

## 1. OpenRC (`/etc/init.d/arise`)

Create `/etc/init.d/arise`:
```sh
#!/sbin/openrc-run

name="ARISE Daemon"
description="Adaptive Runtime for Inference Service Continuity at the Edge"
command="/usr/local/bin/arised"
command_args="/etc/arise/arise.yaml"
pidfile="/run/arise/arised.pid"
command_background="yes"
output_log="/var/log/arise.log"
error_log="/var/log/arise.err"

export ARISE_PLUGIN_DIR="/etc/arise/plugins"
export ARISE_RUN_DIR="/run/arise"

depend() {
    need localmount
    after bootmisc
}

start_pre() {
    checkpath -d -m 0755 /run/arise /var/lib/arise /etc/arise
}
```

Make it executable and enable:
```bash
chmod +x /etc/init.d/arise
rc-update add arise default
rc-service arise start
```

## 2. Runit (`/etc/sv/arise/run`)

Create `/etc/sv/arise/run`:
```sh
#!/bin/sh
exec 2>&1
mkdir -p /run/arise /var/lib/arise
export ARISE_PLUGIN_DIR="/etc/arise/plugins"
export ARISE_RUN_DIR="/run/arise"
exec /usr/local/bin/arised /etc/arise/arise.yaml
```
Make executable: `chmod +x /etc/sv/arise/run` and link to service dir: `ln -s /etc/sv/arise /var/service/`.

## 3. Manual Foreground Execution

```bash
mkdir -p /run/arise /var/lib/arise /etc/arise/plugins
export ARISE_PLUGIN_DIR="/etc/arise/plugins"
export ARISE_RUN_DIR="/run/arise"
/usr/local/bin/arised /etc/arise/arise.yaml
```
