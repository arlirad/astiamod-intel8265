#!/bin/sh
# Host-side unit tests for the Intel 8265 driver helpers.
set -eu

root=$(CDPATH='' cd -- "$(dirname -- "$0")/.." && pwd)
kernel=${ASTIA_KERNEL_SOURCE_DIR:-$root/../astiakrn}
wifi_include=${ASTIA_WIFI_INCLUDE_DIR:-$root/../astiamod-wifi/src/include}
build=${INTEL8265_HOST_BUILD:-$root/build-host}
cxx=${CXX:-g++}
cxxflags=${CXXFLAGS:-}

if [ ! -f "$kernel/include/astia/common.hpp" ]; then
    echo "Astia kernel headers missing: $kernel" >&2
    exit 1
fi

if [ ! -f "$wifi_include/wifi.hpp" ]; then
    echo "astiamod-wifi header missing: $wifi_include/wifi.hpp" >&2
    exit 1
fi

set -- \
    -DASTIA_KERNEL_SOURCE_DIR="$kernel" \
    -DASTIA_WIFI_INCLUDE_DIR="$wifi_include" \
    -DARCH="${ARCH:-x86_64}" \
    -DASTIA_BUILD_TESTS=ON \
    -DCMAKE_CXX_COMPILER="$cxx"

if [ -n "$cxxflags" ]; then
    flags=$(printf '%s\n' "$cxxflags" | sed 's/ /;/g')
    set -- "$@" \
        -DASTIA_HOST_SANITIZER_COMPILE_OPTIONS="$flags" \
        -DASTIA_HOST_SANITIZER_LINK_OPTIONS="$flags"
fi

cmake -S "$root" -B "$build" -G Ninja "$@"
cmake --build "$build" --parallel \
    "${JOBS:-$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 1)}" \
    --target \
    intel8265_unit_target \
    intel8265_transport_unit_target \
    intel8265_firmware_loader_unit_target \
    intel8265_rx_unit_target \
    intel8265_tx_unit_target \
    intel8265_alive_unit_target \
    intel8265_mvm_unit_target \
    intel8265_scan_unit_target

ctest --test-dir "$build" --output-on-failure -R '^intel8265_'
