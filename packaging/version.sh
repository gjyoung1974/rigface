#!/bin/sh
# Print the package version: VERSION if set, else from `git describe`
# (tag v1.2.3 -> 1.2.3, three commits later -> 1.2.3+3.gabcdef), else
# 0.0~git<date>.<commit>. Used by build-deb.sh and build-appimage.sh.
set -eu
cd "$(dirname "$0")/.."
if [ -n "${VERSION:-}" ]; then
    echo "$VERSION"
elif desc=$(git describe --tags --match 'v[0-9]*' 2>/dev/null); then
    echo "$desc" | sed -e 's/^v//' -e 's/-\([0-9]*\)-g/+\1.g/'
else
    echo "0.0~git$(date -u +%Y%m%d).$(git rev-parse --short HEAD 2>/dev/null || echo local)"
fi
