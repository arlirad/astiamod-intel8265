#pragma once

#include <astia/common.hpp>
#include <astia/core/task.hpp>

#include "platform.hpp"

namespace astia::intel8265 {
    /*
     * Low-level PCIe transport for the 8265 (iwlwifi "8000" family).
     *
     * This layer owns the CSR register window, MAC access arbitration and
     * the first bring-up steps (APM init, master stop, software reset).
     * Firmware upload and the command queues build on top of it.
     */
    class transport {
        public:
        explicit transport(platform& hardware) : _hardware(hardware) {}

        // Plain BAR0 access.
        u32  read(u32 offset);
        void write(u32 offset, u32 value);
        void set_bits(u32 offset, u32 mask);
        void clear_bits(u32 offset, u32 mask);
        void set_bits_mask(u32 offset, u32 mask, u32 value);

        // Read `offset` until `(value & mask) == (bits & mask)`.
        bool poll_bits(u32 offset, u32 bits, u32 timeout_us);
        bool poll_bits_mask(u32 offset, u32 bits, u32 mask, u32 timeout_us);

        // MAC access arbitration: peripheral and direct accesses need it.
        bool grab_nic_access();
        void release_nic_access();

        bool nic_awake() const {
            return _nic_awake;
        }

        void delay(u32 microseconds) {
            _hardware.udelay(microseconds);
        }

        // Indirect peripheral access.
        u32  read_prph(u32 address);
        void write_prph(u32 address, u32 value);

        // FH DMA: hand one chunk to the uCode-load channel and wait for it.
        void program_fh(u32 destination, u64 dma_address, u32 bytes);

        // uCode bring-up: arm the load interrupt, drop software RFKILL, then
        // wait for the ALIVE interrupt and read device DRAM.
        void enable_fw_load();
        bool read_mem(u32 address, u32* out, usz dwords);
        bool write_mem(u32 address, const u32* values, usz dwords);

        // Bring-up steps.
        bool apm_stop_master();

#if defined(ASTIA_MODULE_ET_REL)
        // Module call paths run inside coroutines, so long hardware polls
        // suspend on the kernel timer instead of spinning the CPU.
        core::task<bool> wait_fh_tx(u32 timeout_us = 0);
        core::task<bool> wait_alive(u32 timeout_us = 0);
        core::task<bool> prepare_card_hw();
        core::task<bool> apm_init();
        core::task<void> sw_reset();
        core::task<bool> stop_fh_dma();
#else
        // Host unit tests drive the transport synchronously with a fake
        // platform; keep the bounded busy-wait shaped API for them.
        bool wait_fh_tx(u32 timeout_us = 0);
        bool wait_alive(u32 timeout_us = 0);
        bool prepare_card_hw();
        bool apm_init();
        void sw_reset();
        bool stop_fh_dma();
#endif

        private:
        bool set_hw_ready();
#if defined(ASTIA_MODULE_ET_REL)
        core::task<bool> poll_bits_mask_async(u32 offset, u32 bits, u32 mask,
                                              u32 timeout_us);
#endif

        platform& _hardware;
        bool      _nic_awake = false;
    };
} // namespace astia::intel8265
