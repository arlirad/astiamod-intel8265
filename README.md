# astiamod-intel8265

The Intel 8265 Wi-Fi driver for [Astia](https://example.invalid/astia).

Moved out of the Astia kernel repository (`modules/intel8265`) so the
driver can evolve independently.  It builds as a library object
(`driver.module.o`) that the `wifi` module links into `wifi.km`.

## Building

As part of an Astia build (picked up automatically from a sibling
checkout, or explicitly):

    cmake -S <astia> -B build -DASTIAMOD_INTEL8265_DIR=$PWD

Standalone (unit tests only), against an Astia checkout:

    cmake -S . -B build -DASTIA_KERNEL_SOURCE_DIR=<astia> -DARCH=x86_64 \
          -DASTIA_BUILD_TESTS=ON
    cmake --build build

## Layout

- `intel8265/` - module manifest (`module.yaml`) and kernel CMake integration
- `src/` - driver sources and headers:
  - `driver.cpp/.hpp` - PCIe 8265 driver (transport, firmware, init/runtime)
  - `transport.*`, `rx.*`, `tx.*`, `firmware_loader.*`, `mvm.*`, `alive.*`,
    `scan.*`
  - `nvm_gt.hpp`, `phy_db_gt.hpp` - reference data captured from stock iwlwifi
- `tests/` - host unit tests
- `docs/STATUS.md` - the bring-up record and open questions
