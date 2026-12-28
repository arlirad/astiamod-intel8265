#pragma once

#include <astia/hw/driver.hpp>
#include <astia/hw/pci.hpp>
#include <astia/net/registry.hpp>

#if __has_include(<astia/di/context.hpp>)
#include <astia/di/context.hpp>
#define ASTIA_INTEL8265_DI_CONTEXT 1
#endif

namespace astia::intel8265 {
    /// Registry accessors that follow the kernel's current DI-based service
    /// resolution while remaining buildable against the older free-function
    /// accessors used by the 8265 bring-up tree.
#if defined(ASTIA_INTEL8265_DI_CONTEXT)
    inline astia::hw::pci_registry& pci_devices() {
        return *astia::di::current().resolve<astia::hw::pci_registry>();
    }

    inline astia::hw::driver_registry& hardware_drivers() {
        return *astia::di::current().resolve<astia::hw::driver_registry>();
    }

    inline astia::net::registry& network_devices() {
        return *astia::di::current().resolve<astia::net::registry>();
    }
#else
    inline astia::hw::pci_registry& pci_devices() {
        return astia::hw::pci_devices();
    }

    inline astia::hw::driver_registry& hardware_drivers() {
        return astia::hw::drivers();
    }

    inline astia::net::registry& network_devices() {
        return astia::net::devices();
    }
#endif
} // namespace astia::intel8265
