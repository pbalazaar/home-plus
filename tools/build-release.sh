#!/bin/sh
# Builds the launcher and its service for the TV and packages dist/*.ipk.
# Needs WEBOS_SDK (the openlgtv/buildroot-nc4 toolchain), make and Node 16+.
# Used by docker/Dockerfile and .github/workflows/ci.yml.
set -eu
cd "$(dirname "$0")/.."
: "${WEBOS_SDK:?set WEBOS_SDK to the arm-webos-linux-gnueabi_sdk-buildroot directory}"

make -C native webos WEBOS_SDK="$WEBOS_SDK"
make -C service -j"$(nproc 2>/dev/null || echo 2)" webos WEBOS_SDK="$WEBOS_SDK"
rm -f dist/*.ipk
node tools/build.mjs
ls -l dist/*.ipk
