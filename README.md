# astiamod-intel8265

Intel 8265 Wi-Fi driver for [Astia](https://example.invalid/astia).

The driver is a standalone loadable module (`intel8265.km`) that depends on the
Wi-Fi control plane in
[astiamod-wifi](https://github.com/arlirad/astiamod-wifi) (`wifi.km`) and the
network stack modules (`eth`, `ip`, `udp`, `tcp`).  It binds the PCI function
`8086:24fd`, brings up firmware and the radio, registers a
`astia::wifi::device`, and publishes the `wln0` packet netdev.

## Building

As part of an Astia build alongside `astiamod-wifi` (auto-discovered sibling
checkouts, or explicit):

    cmake -S <astia> -B build \
          -DASTIA_EXTERNAL_MODULE_REPOS="$PWD;$PWD/../astiamod-wifi"

Standalone against an Astia kernel checkout and an `astiamod-wifi` checkout:

    ASTIA_KERNEL_SOURCE_DIR=../astiakrn \
    ASTIA_WIFI_INCLUDE_DIR=../astiamod-wifi/src/include ./build.sh

Override `ASTIA_WIFI_INCLUDE_DIR` when `astiamod-wifi` is not a sibling
checkout.  Host unit tests:

    ASTIA_KERNEL_SOURCE_DIR=../astiakrn tests/host.sh

The module needs `/mod/firmware/iwlwifi-8265-36.ucode`, normally installed by
the `firmwareintel8265` package (the `modintel8265` package depends on it).
Without it the driver fails to bring up the radio.

## Layout

- `module.yaml` - devd module manifest
- `intel8265/` - kernel CMake integration
- `src/` - PCIe transport, firmware loading, command queues, station and scan
  path, netdev data plane, and `module_main.cpp`
- `tests/` - host unit tests
- `docs/STATUS.md` - hardware bring-up record and open questions
