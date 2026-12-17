#!/usr/bin/env bash
# Run ON THE LAPTOP. Copies the working tree to the Pi (never deletes there).
# usage: scripts/pi/deploy.sh user@pi-address [remote-directory]
set -eu
target=${1:?usage: scripts/pi/deploy.sh user@pi-address [remote-directory]}
cd "$(dirname "$0")/../.."
rsync -a --exclude build --exclude validation_logs ./ "$target:${2:-ARISE-V2}/"
echo "Now: ssh -t $target 'cd ${2:-ARISE-V2} && scripts/pi/verify.sh'"
