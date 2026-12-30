#!/usr/bin/env bash
set -euo pipefail

export DEBIAN_FRONTEND=noninteractive
export TZ=Etc/UTC
source "${1:-./build_deps.sh}"

mapfile -t deps < <(printf '%s' "$DEPS_DEBIAN" | tr ',' '\n' | grep -vE '(:i386$|^meson$)')
apt-get update
apt-get -o Acquire::Queue-Mode=access install -y \
    "${deps[@]}" \
    ca-certificates git sudo python3 python3-pip clang \
    appstream libcmocka-dev libglfw3-dev libxi-dev
