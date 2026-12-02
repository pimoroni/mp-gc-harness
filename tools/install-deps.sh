#!/bin/sh
set -e
wanted="python3 binutils gcc qemu-user valgrind"
for arch in "$@"; do
    wanted="$wanted $(awk -v arch="$arch" '$1 == arch { $1 = ""; print }' "$(dirname "$0")/ci-packages.txt")"
done
apt-get update -qq
packages=""
for package in $wanted; do
    if apt-cache show "$package" >/dev/null 2>&1; then
        packages="$packages $package"
    else
        echo "skipping unavailable package $package"
    fi
done
DEBIAN_FRONTEND=noninteractive apt-get install -y -qq --no-install-recommends $packages
