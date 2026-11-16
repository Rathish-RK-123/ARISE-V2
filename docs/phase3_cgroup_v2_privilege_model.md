# Phase 3 Step 1 — cgroup v2 privilege model

This is an investigation and deployment proposal only. No cgroup runtime code
is changed by this document.

## Raw investigation output

Command:

```sh
id
whoami
cat /proc/self/cgroup
mount | grep cgroup2
mkdir /sys/fs/cgroup/arise-test
printf 'max 100000\n' > /sys/fs/cgroup/arise-test/cpu.max
rmdir /sys/fs/cgroup/arise-test
ps -p 1 -o comm=
```

Output:

```text
uid=1000(rk) gid=1000(rk) groups=1000(rk),4(adm),24(cdrom),27(sudo),30(dip),46(plugdev),100(users),114(lpadmin)
rk
0::/user.slice/user-1000.slice/user@1000.service/app.slice/app-org.chromium.Chromium-4002.scope
cgroup2 on /sys/fs/cgroup type cgroup2 (rw,nosuid,nodev,noexec,relatime,nsdelegate,memory_recursiveprot)
mkdir: cannot create directory ‘/sys/fs/cgroup/arise-test’: Permission denied
/bin/bash: line 6: /sys/fs/cgroup/arise-test/cpu.max: No such file or directory
rmdir: failed to remove '/sys/fs/cgroup/arise-test': No such file or directory
systemd
```

The directory creation failed with `Permission denied`; the subsequent
`cpu.max` write necessarily failed because the directory was never created.
The host has cgroup v2 and systemd is PID 1, but this development process is
not in an ARISE delegated service subtree.

## Option A — root

The present `systemd/arised.service.in` omits `User=` and `Group=`, which for a
system service means root. An explicit root configuration is:

```ini
[Service]
User=root
Group=root
```

Alternatively, leaving both directives absent retains the current root
behaviour. At the time of this Step 1 investigation, the pre-rectification
cgroup code silently fell back to `/tmp/cgroup_mock/arise` on failure. That
fallback has since been removed: the current manager returns an explicit
unavailable or permission error and never uses a `/tmp` production root. The
historical finding is retained here only to explain the privilege-model
requirement.

Root makes cgroup writes straightforward, but a compromised `arised` process
has full root access to the device. That is an unacceptable default security
posture for a hardened, unattended edge daemon, even though it works.

## Option B — delegated, unprivileged

Create the dedicated account at package install time (none exists in this
environment):

```text
# /usr/lib/sysusers.d/arise.conf
u arise - "ARISE runtime service account" /var/lib/arise
```

Place the service in a dedicated slice and delegate its own subtree:

```ini
# /etc/systemd/system/arise.slice
[Unit]
Description=ARISE workload cgroup subtree

# /etc/systemd/system/arised.service.d/cgroup-delegation.conf
[Service]
User=arise
Group=arise
Slice=arise.slice
Delegate=yes
DelegateSubgroup=main
```

`Delegate=yes` permits management only below ARISE's unit cgroup: systemd
continues to own the unit cgroup and every ancestor, while ARISE owns its
private descendant subtree. For an unprivileged service, systemd makes the
unit cgroup accessible to that service user. This is the documented semantics
of [systemd.resource-control(5)](https://www.freedesktop.org/software/systemd/man/latest/systemd.resource-control.html), not access to the whole cgroup filesystem.
`DelegateSubgroup=main` keeps the daemon's own processes out of the delegated
parent so controller-enabled child workload cgroups can be created. It
requires a sufficiently recent systemd (the investigated host is systemd 255).

The future manager must read its `0::` path from `/proc/self/cgroup` at
startup, derive the corresponding cgroup-v2 path below `/sys/fs/cgroup`, and
operate only below that verified delegated boundary. It must reject absolute
or traversal workload identifiers and never use a hardcoded `/sys/fs/cgroup/arise`
root or touch sibling/other-unit cgroups. If launched directly, under a
non-systemd init system, or without delegated write access, real cgroup
control is **UNAVAILABLE**: log the reason loudly and return that status. Do
not substitute a `/tmp` mock or report working-looking resource values.

## Recommendation

Use **Option B** as the packaged deployment default. It gives the ARISE
service only the resource-control authority it needs within its own subtree,
which is materially safer than making an unattended inference daemon root.
Option A is a documented development/recovery fallback only, not the hardened
default.

Real cgroup-v2 writes cannot be tested in this current development session:
the actual create attempt received `Permission denied`. Real validation must
run on the Raspberry Pi or another systemd-controlled host where ARISE runs as
root or, preferably, inside the configured delegated service subtree. No
implementation should claim real cgroup behaviour in this sandbox until that
validation exists.
