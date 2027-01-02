#include "driver.hpp"

#include <astia/api/wifi.h>
#include <astia/arch/cpu.hpp>
#include <astia/arch/spinlock_guard.hpp>
#include <astia/arch/timer.hpp>
#include <astia/atomic.hpp>
#include <astia/di/context.hpp>
#include <astia/log.hpp>
#include <astia/mm/dma_buffer.hpp>
#include <astia/mm/heap.hpp>
#include <astia/module.hpp>
#include <astia/net/bus.hpp>
#include <astia/net/netlink.hpp>
#include <astia/net/registry.hpp>

#include "delay.hpp"
#include "dma.hpp"
#include "firmware.hpp"
#include "firmware_loader.hpp"
#include "kernel_services.hpp"
#include "mvm.hpp"
#include "nvm_gt.hpp"
#include "phy_db_gt.hpp"
#include "registers.hpp"
#include "rx.hpp"
#include "scan_gt.hpp"

namespace {
    using logs = astia::log::context<"intel8265">;
} // namespace

namespace astia::intel8265 {
    namespace {
        /// Owns the init image's NVM/PHY DB notifications across the hand-off:
        /// the RX scratch is reused per frame, and the runtime boot needs the
        /// bytes after the init uCode is gone.  Kept at file scope because it
        /// carries a 64 KiB backing store.
        calibration_collector calibration_store;

        // MAC_CONTEXT 0, captured from stock iwlwifi (GT).
        constexpr u8 mac_ctx_capture_0[] = {
            0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x05, 0x00, 0x00, 0x00, 0x00,
            0x00, 0x00, 0x00, 0xf8, 0x34, 0x41, 0x26, 0x4a, 0x58, 0x00, 0x00, 0x00, 0x00,
            0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x0f, 0x00, 0x00, 0x00, 0x15, 0x00, 0x00,
            0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
            0x44, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
            0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x00,
            0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x08, 0x00,
            0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
            0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
            0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
            0x00, 0x00, 0x0a, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
            0x00, 0x00, 0x00, 0x00, 0x00,
        };

        // MAC_CONTEXT 1, captured from stock iwlwifi (GT).
        constexpr u8 mac_ctx_capture_1[] = {
            0x00, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x05, 0x00, 0x00, 0x00, 0x00,
            0x00, 0x00, 0x00, 0xf8, 0x34, 0x41, 0x26, 0x4a, 0x58, 0x00, 0x00, 0x00, 0x00,
            0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x0f, 0x00, 0x00, 0x00, 0x15, 0x00, 0x00,
            0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
            0x44, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
            0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x00,
            0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x08, 0x00,
            0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
            0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
            0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
            0x00, 0x00, 0x0a, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
            0x00, 0x00, 0x00, 0x00, 0x00,
        };

        // MAC_CONTEXT 2, captured from stock iwlwifi (GT).
        constexpr u8 mac_ctx_capture_2[] = {
            0x00, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x05, 0x00, 0x00, 0x00, 0x00,
            0x00, 0x00, 0x00, 0xf8, 0x34, 0x41, 0x26, 0x4a, 0x58, 0x00, 0x00, 0x00, 0x00,
            0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x0f, 0x00, 0x00, 0x00, 0x15, 0x00, 0x00,
            0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
            0x44, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x0f, 0x00, 0xff, 0x03, 0x02,
            0x01, 0x00, 0x00, 0x0f, 0x00, 0xff, 0x03, 0x02, 0x02, 0x00, 0x00, 0x0f, 0x00,
            0xff, 0x03, 0x02, 0x04, 0x00, 0x00, 0x0f, 0x00, 0xff, 0x03, 0x02, 0x08, 0x00,
            0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
            0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
            0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
            0x00, 0x00, 0x0a, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
            0x00, 0x00, 0x00, 0x00, 0x00,
        };

        struct mac_ctx_capture {
            const u8* data = nullptr;
            usz       size = 0;
        };

        constexpr mac_ctx_capture mac_ctx_captures[] = {
            {mac_ctx_capture_0, sizeof mac_ctx_capture_0},
            {mac_ctx_capture_1, sizeof mac_ctx_capture_1},
            {mac_ctx_capture_2, sizeof mac_ctx_capture_2},
        };
    } // namespace
    namespace {
        constexpr astia::u16 intel_vendor  = 0x8086;
        constexpr astia::u16 wireless_8265 = 0x24fd;

        astia::u16 le16(const astia::u8* data) {
            return static_cast<astia::u16>(data[0]) | static_cast<astia::u16>(data[1])
                                                          << 8;
        }

        constexpr char firmware_path[]    = "/mod/firmware/iwlwifi-8265-36.ucode";
        constexpr char calibration_path[] = "/mod/firmware/calibration.bin";
        // DMA region slot for the paging blocks (RX uses 0-2, TX 3-5).
        constexpr astia::usz paging_region      = 6;
        constexpr astia::usz firmware_max_bytes = 4 * 1024 * 1024;

        driver instance;
    } // namespace

    void pcie_platform::attach(astia::hw::pci_mmio_region& bar) {
        _base = reinterpret_cast<volatile astia::u8*>(bar.base());
    }

    astia::u32 pcie_platform::read32(astia::u32 offset) {
        return *reinterpret_cast<volatile astia::u32*>(_base + offset);
    }

    void pcie_platform::write32(astia::u32 offset, astia::u32 value) {
        *reinterpret_cast<volatile astia::u32*>(_base + offset) = value;
    }

    void pcie_platform::udelay(astia::u32 microseconds) {
        if (microseconds == 0 || astia::arch::timer_resolution_ns() == 0)
            return;

        const astia::u64 start = astia::arch::timer_ns();
        const astia::u64 span  = static_cast<astia::u64>(microseconds) * 1000;

        while (astia::arch::timer_ns() - start < span) {
            astia::arch::cpu::relax();
        }
    }

    const char* driver::name() const {
        return "intel8265";
    }

    bool driver::match(const astia::hw::device_info& info) const {
        const auto* pci = astia::hw::pci_device_info::get(info);

        return pci != nullptr && pci->device().vendor_id == intel_vendor &&
               pci->device().device_id == wireless_8265;
    }

    bool radio::scan() {
        return _owner != nullptr && _owner->start_scan();
    }

    astia::usz radio::scan_results(astia::wifi::bss_info* out, astia::usz capacity) {
        return _owner != nullptr ? _owner->copy_scan_results(out, capacity) : 0;
    }

    bool radio::connect(const char* ssid, const char* passphrase) {
        return _owner != nullptr && _owner->start_connect(ssid, passphrase);
    }

    bool radio::disconnect() {
        return _owner != nullptr && _owner->disconnect_station();
    }

    bool radio::connected() const {
        return _owner != nullptr && _owner->_connected;
    }

    bool radio::set_key(astia::u8 kind, const astia::u8* key, astia::usz length) {
        return _owner != nullptr && _owner->start_key_install(kind, key, length);
    }

    bool radio::eapol(const astia::u8* frame, astia::usz length) {
        return _owner != nullptr && _owner->send_eapol_frame(frame, length);
    }

    bool driver::start_connect(const char* ssid, const char* passphrase) {
        (void) passphrase;

        if (ssid == nullptr)
            return false;

        stop_data_poll();
        _netdev.clear_link_flags(astia::net::link_up);

        _pairwise_valid = false;

        _associated  = false;
        _connected   = false;
        _eapol_head  = 0;
        _eapol_count = 0;

        usz length = 0;

        while (ssid[length] != '\0' && length <= scan_ssid_max) {
            ++length;
        }

        if (length == 0 || length > scan_ssid_max)
            return false;

        const bool wildcard = length == 1 && ssid[0] == '*';

        scan_bss target{};

        bool found = false;

        {
            const astia::arch::interrupt_spinlock_guard guard(_scan_lock);

            for (usz index = 0; index < _scan.count() && !found; ++index) {
                const scan_bss& bss = _scan.at(index);

                if (wildcard) {
                    if (bss.ssid_length != 0) {
                        target = bss;
                        found  = true;
                    }

                    continue;
                }

                if (bss.ssid_length != length)
                    continue;

                bool match = true;

                for (usz byte = 0; byte < length; ++byte) {
                    if (bss.ssid[byte] != static_cast<u8>(ssid[byte])) {
                        match = false;

                        break;
                    }
                }

                if (match) {
                    target = bss;
                    found  = true;
                }
            }
        }

        if (!found) {
            logs::info("connect: ssid not in scan table, triggering scan");
            astia::log::flush();
            (void) start_scan();

            return false;
        }

        logs::info("connect: target bssid=%x:%x:%x:%x:%x:%x ch=%u sec=%u",
                   static_cast<unsigned>(target.bssid[0]),
                   static_cast<unsigned>(target.bssid[1]),
                   static_cast<unsigned>(target.bssid[2]),
                   static_cast<unsigned>(target.bssid[3]),
                   static_cast<unsigned>(target.bssid[4]),
                   static_cast<unsigned>(target.bssid[5]),
                   static_cast<unsigned>(target.channel),
                   static_cast<unsigned>(target.cipher));
        astia::log::flush();

        if (astia::atomic_ref<u8>(_connect_running)
                .exchange(1, astia::memory_order::acq_rel) != 0)
            return false;

        // Stop a background scan and let the connect coroutine wait for its
        // final RX drain, so scan and connect do not consume each other's
        // command replies.
        astia::atomic_ref<u8>(_scan_cancel).store(1, astia::memory_order::release);

        auto spawned = astia::core::det_task::then(connect_station(target), [this](auto) {
            astia::atomic_ref<u8>(_connect_running)
                .store(0, astia::memory_order::release);
        });

        if (!spawned.started) {
            astia::atomic_ref<u8>(_connect_running)
                .store(0, astia::memory_order::release);

            return false;
        }

        return true;
    }

    astia::core::task<bool> driver::connect_station(scan_bss target) {
        // Let the netlink request return before any hardware work; connect
        // then proceeds asynchronously from the timer/scheduler context.
        co_await astia::core::delay(1);

        while (astia::atomic_ref<u8>(_scan_running).load(astia::memory_order::acquire) !=
               0) {
            co_await astia::core::delay(2'000'000ull);
        }

        const span<u8> scratch(static_cast<u8*>(_rx_scratch.data()),
                               _rx_scratch.pages() * astia::mm::heap::page_bytes);
        rx_packet      pkt;

        // Drop stale scan notifications quietly so the time-sensitive
        // connect command sequence is not stretched by logging them.
        while (_rx.next_frame(scratch, pkt)) {
        }

        _current = target;

        const u8 band    = target.channel > 14 ? 0 : 1;
        const u8 channel = static_cast<u8>(target.channel);

        struct phy_state {
            u32  active_id   = 0xff;
            u32  active_ptr  = 0;
            u32  entry       = 0;
            u32  valid       = 0;
            u32  active_idx  = 0;
            u32  pending_idx = 0;
            u32  stored_ch   = 0;
            u32  active_ci   = 0;
            u32  pending_ci  = 0;
            bool ok          = false;
        };

        const auto read_phy = [&]() -> phy_state {
            phy_state state;

            if (!_link.grab_nic_access())
                return state;

            u32 gb[2]{};
            u32 meta[2]{};
            u32 ctx[14]{};

            (void) _link.read_mem(0x810da4, gb, 2);
            (void) _link.read_mem(0x44dd1c, meta, 2);
            (void) _link.read_mem(0x44dce4, ctx, 14);
            _link.release_nic_access();

            state.active_id   = gb[0] & 0xff;
            state.active_ptr  = gb[1];
            state.entry       = meta[1];
            state.valid       = (meta[1] >> 0) & 0xff;
            state.active_idx  = (meta[1] >> 8) & 0xff;
            state.pending_idx = (meta[1] >> 16) & 0xff;
            state.stored_ch   = (meta[1] >> 24) & 0xff;
            state.active_ci   = ctx[(state.active_idx & 0x1f) * 7 + 2];
            state.pending_ci  = ctx[(state.pending_idx & 0x1f) * 7 + 2];
            state.ok          = state.active_id == 0 && state.valid == 1 &&
                       (state.active_ci & 0xff) == band &&
                       ((state.active_ci >> 8) & 0xff) == channel;
            return state;
        };

        const auto log_phy = [&](const char* tag) {
            const phy_state state = read_phy();

            logs::info("phy %s: id=%x ptr=%x entry=%x valid=%u act=%u pend=%u "
                       "ch=%u aci=%x pci=%x ok=%d",
                       tag, static_cast<unsigned>(state.active_id),
                       static_cast<unsigned>(state.active_ptr),
                       static_cast<unsigned>(state.entry),
                       static_cast<unsigned>(state.valid),
                       static_cast<unsigned>(state.active_idx),
                       static_cast<unsigned>(state.pending_idx),
                       static_cast<unsigned>(state.stored_ch),
                       static_cast<unsigned>(state.active_ci),
                       static_cast<unsigned>(state.pending_ci), state.ok ? 1 : 0);

            if (_link.grab_nic_access()) {
                u32 iface[8]{};
                u32 bind[12]{};

                (void) _link.read_mem(0x8137bc, iface, 8);
                (void) _link.read_mem(0x807618, bind, 12);
                logs::info(
                    "iface %s: %x %x %x %x %x %x %x %x", tag,
                    static_cast<unsigned>(iface[0]), static_cast<unsigned>(iface[1]),
                    static_cast<unsigned>(iface[2]), static_cast<unsigned>(iface[3]),
                    static_cast<unsigned>(iface[4]), static_cast<unsigned>(iface[5]),
                    static_cast<unsigned>(iface[6]), static_cast<unsigned>(iface[7]));
                logs::info("bind %s: %x %x %x %x %x %x %x %x %x %x", tag,
                           static_cast<unsigned>(bind[0]), static_cast<unsigned>(bind[1]),
                           static_cast<unsigned>(bind[2]), static_cast<unsigned>(bind[3]),
                           static_cast<unsigned>(bind[4]), static_cast<unsigned>(bind[5]),
                           static_cast<unsigned>(bind[6]), static_cast<unsigned>(bind[7]),
                           static_cast<unsigned>(bind[8]),
                           static_cast<unsigned>(bind[9]));

                u32 ptr = iface[0];

                if (ptr >= 0x400000 && ptr < 0x1000000 && (ptr & 3u) == 0) {
                    u32 pfields[4]{};

                    (void) _link.read_mem(ptr + 8, pfields, 4);
                    logs::info("iface0 %s: p+8 %x %x %x %x", tag,
                               static_cast<unsigned>(pfields[0]),
                               static_cast<unsigned>(pfields[1]),
                               static_cast<unsigned>(pfields[2]),
                               static_cast<unsigned>(pfields[3]));
                }

                _link.release_nic_access();
            }

            astia::log::flush();

            return state;
        };

        const auto drain_rx = [&](u32 micros) -> astia::core::task<void> {
            const span<u8> scratch(static_cast<u8*>(_rx_scratch.data()),
                                   _rx_scratch.pages() * astia::mm::heap::page_bytes);
            rx_packet      pkt;
            const u64      start = astia::arch::timer_ns();
            const u64      span  = static_cast<u64>(micros) * 1000ull;

            for (u32 waited = 0; waited < micros; waited += 2000) {
                while (_rx.next_frame(scratch, pkt)) {
                    log_notification(pkt);
                }

                if (start != 0 && astia::arch::timer_ns() - start >= span)
                    break;

                co_await astia::core::delay(2'000'000ull);
            }

            co_return astia::error_t::enone;
        };

        const auto tune = [&](u8          action,
                              const char* tag) -> astia::core::task<phy_state> {
            const bool sent =
                (co_await send_phy_context(action, band, channel)).value_or(false);

            logs::info("phy %s: action=%u sent=%d", tag, static_cast<unsigned>(action),
                       sent ? 1 : 0);
            astia::log::flush();
            co_await drain_rx(30000);

            co_return log_phy(tag);
        };

        log_phy("initial");

        (void) co_await tune(2, "modify");

        logs::info("connect: tuned band=%u channel=%u", static_cast<unsigned>(band),
                   static_cast<unsigned>(channel));
        astia::log::flush();

        // MAC_PM_POWER_TABLE (0xa9), matching Linux's power table update
        // before station creation (flags=1, keep_alive=25s).
        {
            u8 pwr_table[40]{};

            pwr_table[4] = 0x01;
            pwr_table[6] = 0x19;

            const bool sent =
                (co_await send_mvm_command(0xa9, 0x1,
                                           span<const u8>(pwr_table, sizeof pwr_table)))
                    .value_or(false);

            logs::info("connect: pm power table sent=%d int=%x", sent ? 1 : 0,
                       static_cast<unsigned>(_link.read(csr_int)));
            astia::log::flush();
        }

        {
            u8 ctx[sizeof mac_ctx_capture_2];

            for (usz index = 0; index < sizeof mac_ctx_capture_2; ++index) {
                ctx[index] = mac_ctx_capture_2[index];
            }

            ctx[0x34] = 0x44; // ACCEPT_GRP | IN_BEACON
            ctx[0x38] = 0x02; // MAC_QOS_FLG_TGN
            ctx[0x74] = 100;  // beacon interval

            for (usz index = 0; index < 6; ++index) {
                ctx[0x18 + index] = target.bssid[index];
            }

            const bool ctx_sent =
                (co_await send_mvm_command(0x28, 0x1, span<const u8>(ctx, sizeof ctx)))
                    .value_or(false);

            logs::info("connect: mac ctx update sent=%d filter=%x int=%x",
                       ctx_sent ? 1 : 0, static_cast<unsigned>(ctx[0x34]),
                       static_cast<unsigned>(_link.read(csr_int)));
            astia::log::flush();
        }

        // REDUCE_TX_POWER_CMD (0x9f), API v4 (40 bytes): set_mode=SET_MAC,
        // mac_context_id=0, pwr_restriction=IWL_DEV_MAX_TX_POWER (0x7fff).
        // Linux sends this on BSS_CHANGED_TXPOWER before transmitting.
        {
            u8 pwr[40]{};

            pwr[8] = 0xff;
            pwr[9] = 0x7f;

            const bool pwr_sent =
                (co_await send_mvm_command(0x9f, 0x1, span<const u8>(pwr, sizeof pwr)))
                    .value_or(false);

            logs::info("connect: tx power sent=%d int=%x", pwr_sent ? 1 : 0,
                       static_cast<unsigned>(_link.read(csr_int)));
            astia::log::flush();
        }

        // ADD_STA for the AP: sta_id 0, MAC context 0, station type LINK.
        {
            u8 add[48]{};

            add[2] = 0xff; // tid_disable_tx
            add[3] = 0xff;

            for (usz index = 0; index < 6; ++index) {
                add[8 + index] = target.bssid[index];
            }

            add[16] = 0;    // sta_id
            add[17] = 0;    // modify_mask: add
            add[24] = 0x00; // station_flags_msk = 0x3c020000
            add[25] = 0x00;
            add[26] = 0x02;
            add[27] = 0x3c;
            add[35] = 0; // station_type IWL_STA_LINK
            add[40] = 0; // tfd_queue_msk = 0
            add[41] = 0;
            add[42] = 0;
            add[43] = 0;

            const bool sent =
                (co_await send_mvm_command(0x18, 0x1, span<const u8>(add, sizeof add)))
                    .value_or(false);

            logs::info("connect: add ap sta sent=%d int=%x", sent ? 1 : 0,
                       static_cast<unsigned>(_link.read(csr_int)));
            astia::log::flush();
        }

        // LQ_CMD for station 0, matching Linux's initial TLC setup for the
        // AP station.  Linux sends this immediately after ADD_STA and again
        // after the queue-mask update.
        constexpr u8 lq_sta0[88] = {
            0x00, 0x00, 0x00, 0x00, 0x02, 0x00, 0x01, 0x03, 0x00, 0x00, 0x00, 0x00, 0xa0,
            0x0f, 0x03, 0x3f, 0x00, 0x00, 0x00, 0x00, 0x0d, 0x40, 0x00, 0x00, 0x0d, 0x80,
            0x00, 0x00, 0x0d, 0x40, 0x00, 0x00, 0x0d, 0x80, 0x00, 0x00, 0x0d, 0x40, 0x00,
            0x00, 0x0d, 0x80, 0x00, 0x00, 0x0d, 0x40, 0x00, 0x00, 0x0d, 0x80, 0x00, 0x00,
            0x0d, 0x40, 0x00, 0x00, 0x0d, 0x80, 0x00, 0x00, 0x0d, 0x40, 0x00, 0x00, 0x0d,
            0x80, 0x00, 0x00, 0x0d, 0x40, 0x00, 0x00, 0x0d, 0x80, 0x00, 0x00, 0x0d, 0x40,
            0x00, 0x00, 0x0d, 0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        };

        {
            u32        status = 0;
            const bool sent =
                (co_await send_mvm_command(
                     0x4e, 0x1, span<const u8>(lq_sta0, sizeof lq_sta0), &status))
                    .value_or(false);

            logs::info("connect: lq sta0 sent=%d st=%x", sent ? 1 : 0,
                       static_cast<unsigned>(status));
            astia::log::flush();
        }

        {
            // Exact TIME_EVENT_CMD payload captured from Linux during
            // association (protect session, 600 TU).
            constexpr u8 te[36] = {
                0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                0x00, 0x00, 0x00, 0x00, 0xf4, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                0x01, 0x00, 0x00, 0x00, 0x58, 0x02, 0x00, 0x00, 0x01, 0x00, 0x03, 0x08,
            };

            const bool te_sent =
                (co_await send_mvm_command(0x29, 0x1, span<const u8>(te, sizeof te)))
                    .value_or(false);

            logs::info("time event add sent=%d int=%x", te_sent ? 1 : 0,
                       static_cast<unsigned>(_link.read(csr_int)));
            astia::log::flush();
        }

        // Allocate DQA management queue 5 to station 0, FIFO 3 (VO).
        {
            u8 scd[12]{};

            const bool started = _tx.start_aux(8, false, 3, 0x40);

            build_scd_queue_cfg_cmd(0, 0, 8, 5, 1, 0, 3, 0x40, 0, scd);

            const bool sent =
                (co_await send_mvm_command(0x1d, 0x1, span<const u8>(scd, sizeof scd)))
                    .value_or(false);

            logs::info("connect: scd q5 started=%d sent=%d int=%x", started ? 1 : 0,
                       sent ? 1 : 0, static_cast<unsigned>(_link.read(csr_int)));
            astia::log::flush();
        }

        // Update the AP station with the allocated queue mask BIT(5).
        {
            u8 add[48]{};

            add[0] = 1;    // STA_MODE_MODIFY
            add[2] = 0xff; // tid_disable_tx
            add[3] = 0xff;

            for (usz index = 0; index < 6; ++index) {
                add[8 + index] = target.bssid[index];
            }

            add[16] = 0;    // sta_id
            add[17] = 0x80; // STA_MODIFY_QUEUES
            add[26] = 0x02; // station_flags_msk = 0x3c020000
            add[27] = 0x3c;
            add[35] = 0;    // station_type IWL_STA_LINK
            add[40] = 0x20; // tfd_queue_msk = BIT(5)
            add[41] = 0;
            add[42] = 0;
            add[43] = 0;

            const bool sent =
                (co_await send_mvm_command(0x18, 0x1, span<const u8>(add, sizeof add)))
                    .value_or(false);

            logs::info("connect: ap sta queue update sent=%d int=%x", sent ? 1 : 0,
                       static_cast<unsigned>(_link.read(csr_int)));
            astia::log::flush();
        }

        if (!send_auth_frame(target)) {
            logs::info("connect: auth send failed");
            astia::log::flush();

            co_return false;
        }

        bool replied     = false;
        u32  auth_status = 0xffff;

        const u64 auth_start       = astia::arch::timer_ns();
        u32       auth_next_resend = 700000;

        while (!replied && astia::arch::timer_ns() - auth_start < 5'600'000'000ull) {
            const u32 waited =
                static_cast<u32>((astia::arch::timer_ns() - auth_start) / 1000ull);

            if (waited >= auth_next_resend && auth_next_resend < 5'600'000) {
                (void) send_auth_frame(target);

                auth_next_resend += 700000;
            }

            while (_rx.next_frame(scratch, pkt)) {
                if (pkt.cmd == 0xc1 && pkt.group == 0x0)
                    capture_eapol(pkt);

                if (pkt.cmd == 0xc1 && pkt.group == 0x0 && pkt.payload_length >= 28) {
                    const u8* frame = pkt.payload + 4;

                    usz flen = static_cast<usz>(pkt.payload[0]) |
                               static_cast<usz>(pkt.payload[1]) << 8;

                    if (flen > pkt.payload_length - 4)
                        flen = pkt.payload_length - 4;

                    bool auth_from_target = true;

                    for (usz index = 0; index < 6; ++index) {
                        if (frame[10 + index] != target.bssid[index])
                            auth_from_target = false;
                    }

                    if (flen >= 24 && (frame[0] & 0xfc) == 0xb0 && auth_from_target) {
                        const u32 status = flen >= 30 ? (static_cast<u32>(frame[28]) |
                                                         static_cast<u32>(frame[29]) << 8)
                                                      : 0xffff;

                        auth_status = status;
                        replied     = true;

                        break;
                    }
                }
            }

            if (replied)
                break;

            co_await astia::core::delay(2000000ull);
        }

        if (!replied || auth_status != 0) {
            logs::info("connect: auth replied=%d status=%x", replied ? 1 : 0,
                       static_cast<unsigned>(auth_status));
            logs::info("connect: authentication failed");
            astia::log::flush();

            co_return false;
        }

        _tx.reclaim_aux(0);

        if (!send_assoc_frame(target)) {
            logs::info("connect: assoc send failed");
            astia::log::flush();

            co_return false;
        }

        bool assoc_done   = false;
        u32  assoc_status = 0xffff;
        u32  assoc_id     = 0;

        const u64 assoc_start       = astia::arch::timer_ns();
        u32       assoc_next_resend = 700000;

        while (!assoc_done && astia::arch::timer_ns() - assoc_start < 4'200'000'000ull) {
            const u32 waited =
                static_cast<u32>((astia::arch::timer_ns() - assoc_start) / 1000ull);

            if (waited >= assoc_next_resend && assoc_next_resend < 4'200'000) {
                (void) send_assoc_frame(target);

                assoc_next_resend += 700000;
            }

            while (_rx.next_frame(scratch, pkt)) {
                if (pkt.cmd == 0xc1 && pkt.group == 0x0)
                    capture_eapol(pkt);

                if (pkt.cmd == 0xc1 && pkt.group == 0x0 && pkt.payload_length >= 28) {
                    const u8* frame = pkt.payload + 4;

                    usz flen = static_cast<usz>(pkt.payload[0]) |
                               static_cast<usz>(pkt.payload[1]) << 8;

                    if (flen > pkt.payload_length - 4)
                        flen = pkt.payload_length - 4;

                    bool assoc_from_target = true;

                    for (usz index = 0; index < 6; ++index) {
                        if (frame[10 + index] != target.bssid[index])
                            assoc_from_target = false;
                    }

                    if (flen >= 24 && (frame[0] & 0xfc) == 0x10 && assoc_from_target) {
                        assoc_status = flen >= 28 ? (static_cast<u32>(frame[26]) |
                                                     static_cast<u32>(frame[27]) << 8)
                                                  : 0xffff;
                        assoc_id     = flen >= 30 ? ((static_cast<u32>(frame[28]) |
                                                  static_cast<u32>(frame[29]) << 8) &
                                                 0x3fff)
                                                  : 0;

                        logs::info("connect: assoc reply fc=%x status=%x aid=%x len=%u",
                                   static_cast<unsigned>(frame[0]),
                                   static_cast<unsigned>(assoc_status),
                                   static_cast<unsigned>(assoc_id),
                                   static_cast<unsigned>(flen));
                        astia::log::flush();

                        assoc_done = true;

                        break;
                    }
                }
            }

            co_await astia::core::delay(2000000ull);
        }

        logs::info("connect: assoc done=%d status=%x aid=%x", assoc_done ? 1 : 0,
                   static_cast<unsigned>(assoc_status), static_cast<unsigned>(assoc_id));
        astia::log::flush();

        if (!assoc_done || assoc_status != 0) {
            logs::info("connect: association failed");
            astia::log::flush();

            co_return false;
        }

        _current    = target;
        _associated = true;

        // Update the MAC context to the associated state: is_assoc = 1,
        // DTIM/beacon interval, listen interval and association ID.
        {
            u8 ctx[sizeof mac_ctx_capture_2];

            for (usz index = 0; index < sizeof mac_ctx_capture_2; ++index) {
                ctx[index] = mac_ctx_capture_2[index];
            }

            ctx[0x04] = 2;    // MODIFY
            ctx[0x34] = 0x47; // keep data/mgmt RX open through the handshake

            for (usz index = 0; index < 6; ++index) {
                ctx[0x18 + index] = target.bssid[index];
            }

            const u32 bi     = 100;
            const u32 dtim   = bi;
            const u32 listen = 10;

            const auto put = [&](usz offset, u32 value) {
                ctx[offset]     = static_cast<u8>(value);
                ctx[offset + 1] = static_cast<u8>(value >> 8);
                ctx[offset + 2] = static_cast<u8>(value >> 16);
                ctx[offset + 3] = static_cast<u8>(value >> 24);
            };

            // iwl_mac_data_sta starts at offset 0x64.
            put(0x64, 1);        // is_assoc
            put(0x74, bi);       // beacon interval (TU)
            put(0x7c, dtim);     // DTIM interval (TU)
            put(0x84, listen);   // listen interval
            put(0x88, assoc_id); // association ID

            u32        status = 0;
            const bool ctx_sent =
                (co_await send_mvm_command(0x28, 0x1, span<const u8>(ctx, sizeof ctx),
                                           &status))
                    .value_or(false);

            logs::info("connect: assoc mac ctx sent=%d st=%x", ctx_sent ? 1 : 0,
                       static_cast<unsigned>(status));
            astia::log::flush();

            if (!ctx_sent) {
                logs::info("connect: assoc mac context failed");
                astia::log::flush();

                co_return false;
            }
        }

        // Update the AP station with the association ID (ADD_STA_MODIFY).
        {
            u8 add[48]{};

            add[0] = 1;    // STA_MODE_MODIFY
            add[2] = 0xff; // tid_disable_tx
            add[3] = 0xff;

            for (usz index = 0; index < 6; ++index) {
                add[8 + index] = target.bssid[index];
            }

            add[16] = 0;    // sta_id
            add[17] = 0;    // modify_mask
            add[26] = 0x02; // station_flags_msk
            add[27] = 0x3c;
            add[35] = 0; // station_type IWL_STA_LINK
            add[36] = static_cast<u8>(assoc_id);
            add[37] = static_cast<u8>(assoc_id >> 8);

            u32        status = 0;
            const bool sent   = (co_await send_mvm_command(
                                   0x18, 0x1, span<const u8>(add, sizeof add), &status))
                                  .value_or(false);

            logs::info("connect: assoc sta sent=%d aid=%x st=%x", sent ? 1 : 0,
                       static_cast<unsigned>(assoc_id), static_cast<unsigned>(status));
            astia::log::flush();

            if (!sent || (status & 0xff) != 1) {
                logs::info("connect: assoc station update failed");
                astia::log::flush();

                co_return false;
            }
        }

        // Reconfigure the BSS client queue 5 for non-QoS station data:
        // disable the management TID owner first, then enable it for TID 0.
        {
            u8 scd[12]{};

            build_scd_queue_cfg_cmd(0, 0, 8, 5, 0, 0, 3, 0, 0, scd);

            u32  status = 0;
            bool sent   = (co_await send_mvm_command(
                             0x1d, 0x1, span<const u8>(scd, sizeof scd), &status))
                            .value_or(false);

            (void) _tx.stop_aux();
            logs::info("connect: data scd disable sent=%d st=%x", sent ? 1 : 0,
                       static_cast<unsigned>(status));
            astia::log::flush();

            const bool started = _tx.start_aux(0, false, 3, 0x40);

            build_scd_queue_cfg_cmd(0, 0, 0, 5, 1, 0, 3, 0x40, 0, scd);

            status = 0;
            sent = (co_await send_mvm_command(0x1d, 0x1, span<const u8>(scd, sizeof scd),
                                              &status))
                       .value_or(false);

            logs::info("connect: data scd q5 started=%d sent=%d st=%x", started ? 1 : 0,
                       sent ? 1 : 0, static_cast<unsigned>(status));
            astia::log::flush();

            if (!started || !sent) {
                logs::info("connect: data queue config failed");
                dump_error_table("connect-fail", 0x811a94);
                astia::log::flush();

                co_return false;
            }
        }

        _connected = true;

        logs::info("connect: associated aid=%x cipher=%u",
                   static_cast<unsigned>(assoc_id), static_cast<unsigned>(target.cipher));
        astia::log::flush();

        if (target.cipher == 0) {
            _netdev.add_link_flags(astia::net::link_up);
            start_data_poll();

            logs::info("connect: open network connected data plane up");
            astia::log::flush();

            co_return true;
        }

        // The AP starts the WPA2 handshake after association.  Deliver the
        // first EAPOL frame to the supplicant; later frames are delivered
        // from send_eapol_frame().
        u8   eapol_frame[ASTIA_WIFI_EAPOL_MAX]{};
        usz  eapol_length = 0;
        bool have_eapol   = pop_eapol(eapol_frame, eapol_length);

        if (!have_eapol)
            have_eapol =
                (co_await wait_eapol(2000000, eapol_frame, eapol_length)).value_or(false);

        if (have_eapol) {
            logs::info("connect: initial eapol len=%u",
                       static_cast<unsigned>(eapol_length));
            astia::log::flush();
            emit_eapol_event(eapol_frame, eapol_length);
        }
        else {
            logs::info("connect: no initial eapol received");
            astia::log::flush();
        }

        co_return true;
    }

    bool driver::disconnect_station() {
        stop_data_poll();
        _netdev.clear_link_flags(astia::net::link_up);

        _pairwise_valid = false;

        _associated  = false;
        _connected   = false;
        _eapol_head  = 0;
        _eapol_count = 0;

        return true;
    }

    u32 driver::device_index() const {
        for (usz index = 0; index < astia::wifi::device_count(); ++index) {
            if (astia::wifi::device_at(index) == &_radio)
                return static_cast<u32>(index);
        }

        return 0;
    }

    bool driver::extract_eapol(const rx_packet& packet, u8* out, usz& length) const {
        if (out == nullptr || packet.cmd != 0xc1 || packet.group != 0x0 ||
            packet.payload_length < 4 + 24 + 8 + 4)
            return false;

        const u8* payload = packet.payload;

        const usz flen = static_cast<usz>(payload[0]) | static_cast<usz>(payload[1]) << 8;

        if (flen < 24 || flen + 4 > packet.payload_length)
            return false;

        const u8* frame = payload + 4;

        // Data frame (not management/control), addressed to us from the AP.
        if ((frame[0] & 0x0c) != 0x08)
            return false;

        for (usz index = 0; index < 6; ++index) {
            if (frame[4 + index] != _mac[index] ||
                frame[10 + index] != _current.bssid[index])
                return false;
        }

        if ((frame[1] & 0x40) != 0)
            return false; // protected frame, not plaintext EAPOL

        usz hdr_len = 24;

        if ((frame[0] & 0x80) != 0) {
            hdr_len += 2; // QoS control

            if ((frame[1] & 0x80) != 0)
                hdr_len += 4; // HT control
        }

        if (flen < hdr_len + 8 + 4)
            return false;

        const u8* llc = frame + hdr_len;

        if (llc[0] != 0xaa || llc[1] != 0xaa || llc[2] != 0x03 || llc[3] != 0x00 ||
            llc[4] != 0x00 || llc[5] != 0x00 || llc[6] != 0x88 || llc[7] != 0x8e)
            return false;

        const usz eapol_len = flen - hdr_len - 8;

        if (eapol_len == 0 || eapol_len > ASTIA_WIFI_EAPOL_MAX)
            return false;

        for (usz index = 0; index < eapol_len; ++index) {
            out[index] = llc[8 + index];
        }

        length = eapol_len;

        return true;
    }

    void driver::capture_eapol(const rx_packet& packet) {
        if (_eapol_count >= 4)
            return;

        u8  frame[ASTIA_WIFI_EAPOL_MAX]{};
        usz length = 0;

        if (!extract_eapol(packet, frame, length))
            return;

        const u8 slot = static_cast<u8>((_eapol_head + _eapol_count) % 4);

        for (usz index = 0; index < length; ++index) {
            _eapol_frames[slot][index] = frame[index];
        }

        _eapol_sizes[slot] = static_cast<u16>(length);

        ++_eapol_count;
    }

    bool driver::pop_eapol(u8* out, usz& length) {
        if (_eapol_count == 0 || out == nullptr)
            return false;

        const u8  slot = _eapol_head;
        const usz size = _eapol_sizes[slot];

        for (usz index = 0; index < size; ++index) {
            out[index] = _eapol_frames[slot][index];
        }

        length      = size;
        _eapol_head = static_cast<u8>((_eapol_head + 1) % 4);

        --_eapol_count;

        return true;
    }

    astia::core::task<bool> driver::wait_eapol(u32 microseconds, u8* out, usz& length) {
        if (out == nullptr)
            co_return false;

        const span<u8> scratch(static_cast<u8*>(_rx_scratch.data()),
                               _rx_scratch.pages() * astia::mm::heap::page_bytes);
        rx_packet      packet;

        const u64 start = astia::arch::timer_ns();
        const u64 span  = static_cast<u64>(microseconds) * 1000ull;

        while ((astia::arch::timer_ns() == 0 || astia::arch::timer_ns() - start < span)) {
            if (pop_eapol(out, length))
                co_return true;

            while (_rx.next_frame(scratch, packet)) {
                if (packet.cmd == 0xc1 && extract_eapol(packet, out, length))
                    co_return true;
            }

            co_await astia::core::delay(2'000'000ull);
        }

        co_return false;
    }

    void driver::emit_eapol_event(const u8* frame, usz length) {
        if (frame == nullptr || length == 0 || length > ASTIA_WIFI_EAPOL_MAX)
            return;

        astia_wifi_eapol message{};

        message.index  = device_index();
        message.length = static_cast<u16>(length);

        for (usz index = 0; index < 6; ++index) {
            message.address[index] = _mac[index];
        }

        for (usz index = 0; index < length; ++index) {
            message.frame[index] = frame[index];
        }

        const bool delivered =
            astia::net::broadcast_netlink_event(ASTIA_NL_WIFI_EAPOL, &message);

        logs::info("eapol event index=%u len=%u delivered=%d type=%u",
                   static_cast<unsigned>(message.index), static_cast<unsigned>(length),
                   delivered ? 1 : 0, static_cast<unsigned>(length > 1 ? frame[1] : 0));
        astia::log::flush();
    }

    bool driver::start_key_install(u8 kind, const u8* key, usz length) {
        if (!_associated || key == nullptr || length != 16 ||
            (kind != ASTIA_WIFI_KEY_PAIRWISE && kind != ASTIA_WIFI_KEY_GROUP))
            return false;

        key_install_request request{};

        request.kind   = kind;
        request.length = length;

        for (usz index = 0; index < length; ++index) {
            request.key[index] = key[index];
        }

        bool launch_worker = false;

        {
            astia::arch::interrupt_spinlock_guard guard(_key_lock);

            if (_key_count >= 4)
                return false;

            _key_queue[_key_tail] = request;
            _key_tail             = static_cast<u8>((_key_tail + 1) % 4);

            ++_key_count;

            if (!_key_worker_running) {
                _key_worker_running = true;
                launch_worker       = true;
            }
        }

        if (!launch_worker)
            return true;

        auto spawned = astia::core::det_task::then(drain_key_queue(), [](auto) {});

        if (!spawned.started) {
            astia::arch::interrupt_spinlock_guard guard(_key_lock);

            _key_worker_running = false;

            return false;
        }

        return true;
    }

    astia::core::task<void> driver::drain_key_queue() {
        while (true) {
            key_install_request request{};

            bool empty = false;

            {
                astia::arch::interrupt_spinlock_guard guard(_key_lock);

                if (_key_count == 0) {
                    _key_worker_running = false;
                    empty               = true;
                }
                else {
                    request   = _key_queue[_key_head];
                    _key_head = static_cast<u8>((_key_head + 1) % 4);

                    --_key_count;
                }
            }

            if (empty)
                co_return astia::error_t::enone;

            (void) co_await install_key(request);
        }
    }

    astia::core::task<bool> driver::install_key(key_install_request request) {
        // Let the netlink request return before any hardware work; the key
        // command then runs asynchronously from the timer/scheduler context.
        co_await astia::core::delay(1);

        const u8 kind = request.kind;

        const u8* key = request.key;

        const usz length = request.length;

        // ADD_STA_KEY v1 (64 bytes): the 8265-36 firmware does not advertise
        // IWL_UCODE_TLV_API_TKIP_MIC_KEYS, so Linux sends API version 1.
        u8 cmd[64]{};

        cmd[0] = 0; // sta_id: AP station

        const bool group = kind == ASTIA_WIFI_KEY_GROUP;

        cmd[1] = group ? 1 : 0; // key_offset

        u16 flags = static_cast<u16>(0x0002 | 0x0008); // CCM | WEP_KEY_MAP

        if (group) {
            flags |= static_cast<u16>(1u << 8);  // key index 1
            flags |= static_cast<u16>(1u << 14); // multicast
        }

        cmd[2] = static_cast<u8>(flags);
        cmd[3] = static_cast<u8>(flags >> 8);

        for (usz index = 0; index < length; ++index) {
            cmd[4 + index] = key[index];
        }

        u32        status = 0;
        const bool sent   = (co_await send_mvm_command(
                               0x17, 0x1, span<const u8>(cmd, sizeof cmd), &status))
                              .value_or(false);

        logs::info("key install kind=%u len=%u sent=%d st=%x",
                   static_cast<unsigned>(kind), static_cast<unsigned>(length),
                   sent ? 1 : 0, static_cast<unsigned>(status));
        astia::log::flush();

        if (!sent || (status & 0xff) != 1)
            co_return false;

        if (!group) {
            for (usz index = 0; index < 16; ++index) {
                _pairwise_key[index] = key[index];
            }

            _pairwise_valid = true;
            _tx_pn          = 1;
        }
        else if (_pairwise_valid) {
            // Start polling only once both keys are installed: the polling
            // IRQ consumes RX frames, including the MVM command reply that a
            // still-queued SET_KEY worker is waiting for.
            _netdev.add_link_flags(astia::net::link_up);
            start_data_poll();

            logs::info("data plane up");
            astia::log::flush();
        }

        co_return true;
    }

    bool driver::send_eapol_frame(const u8* frame, usz length) {
        if (!_associated || frame == nullptr || length == 0 ||
            length > ASTIA_WIFI_EAPOL_MAX)
            return false;

        u8 data_frame[24 + 8 + ASTIA_WIFI_EAPOL_MAX]{};

        data_frame[0] = 0x08; // data
        data_frame[1] = 0x01; // ToDS

        for (usz index = 0; index < 6; ++index) {
            data_frame[4 + index]  = _current.bssid[index];
            data_frame[10 + index] = _mac[index];
            data_frame[16 + index] = _current.bssid[index];
        }

        static constexpr u8 llc[8] = {0xaa, 0xaa, 0x03, 0x00, 0x00, 0x00, 0x88, 0x8e};

        for (usz index = 0; index < sizeof llc; ++index) {
            data_frame[24 + index] = llc[index];
        }

        for (usz index = 0; index < length; ++index) {
            data_frame[32 + index] = frame[index];
        }

        const u32 rate = _current.channel > 14 ? 0x400du : 0x820au;

        if (!_tx.send_frame(span<const u8>(data_frame, 24 + 8 + length), 0, rate))
            return false;

        // Only EAPOL-Key message 2 (non-secure) expects message 3 back.
        bool expects_reply = false;

        if (length >= 7 && frame[1] == 3) {
            const u16 key_info =
                static_cast<u16>(frame[5]) << 8 | static_cast<u16>(frame[6]);

            expects_reply = (key_info & 0x0200) == 0;
        }

        logs::info("eapol send len=%u expect=%d", static_cast<unsigned>(length),
                   expects_reply ? 1 : 0);
        astia::log::flush();

        if (expects_reply)
            launch_eapol_wait();

        return true;
    }

    void driver::launch_eapol_wait() {
        (void) astia::core::det_task::then(run_eapol_wait_async(), [](auto) {});
    }

    astia::core::task<void> driver::run_eapol_wait_async() {
        // Let the netlink request return before polling the RX ring.
        co_await astia::core::delay(1);

        u8  reply[ASTIA_WIFI_EAPOL_MAX]{};
        usz reply_length = 0;

        if ((co_await wait_eapol(1'500'000, reply, reply_length)).value_or(false)) {
            logs::info("eapol reply len=%u", static_cast<unsigned>(reply_length));
            astia::log::flush();
            emit_eapol_event(reply, reply_length);
        }
        else {
            logs::info("eapol reply timeout");
            astia::log::flush();
        }

        co_return astia::error_t::enone;
    }

    void driver::start_data_poll() {
        if (_data_polling || !_netdev_registered)
            return;

        _data_irq.configure(&driver::poll_data_entry, this);

        if (_data_irq.start(5))
            _data_polling = true;
    }

    void driver::stop_data_poll() {
        if (!_data_polling)
            return;

        _data_irq.stop();

        _data_polling = false;
    }

    void driver::poll_data_entry(void* context) {
        static_cast<driver*>(context)->poll_data();
    }

    void driver::poll_data() {
        const span<u8> scratch(static_cast<u8*>(_rx_scratch.data()),
                               _rx_scratch.pages() * astia::mm::heap::page_bytes);
        rx_packet      packet;

        while (_rx.next_frame(scratch, packet)) {
            if (packet.cmd == 0x1c && packet.group == 0)
                handle_tx_response(packet);
            else if (packet.cmd == 0xc1 && packet.group == 0)
                handle_rx_data(packet);
        }

        (void) _netdev.tx().poll();
    }

    void driver::kick_tx(void* context) {
        static_cast<driver*>(context)->service_tx();
    }

    void driver::service_tx() {
        astia::net::tx_request request{};

        while (_netdev.tx().dequeue(request)) {
            const bool open  = _current.cipher == 0;
            const bool valid = _connected && (open || _pairwise_valid) &&
                               request.data != nullptr && request.length >= 14 &&
                               request.length <= 14 + 1500;
            if (!valid) {
                _netdev.tx().complete(request, -EIO);
                continue;
            }

            const u8* eth = request.data;
            u8*       out = _tx_frame;

            const usz header_len  = open ? 24 : 32;
            const usz payload_off = header_len + 8;

            out[0] = 0x08;
            out[1] = open ? 0x01 : 0x41;

            for (usz index = 0; index < 6; ++index) {
                out[4 + index]  = _current.bssid[index];
                out[10 + index] = _mac[index];
                out[16 + index] = eth[index];
            }

            out[22] = 0;
            out[23] = 0;

            if (!open) {
                // CCMP header: PN0 PN1 0 (0x20 | keyid << 6) PN2..PN5.
                const u64 pn = _tx_pn++;

                out[24] = static_cast<u8>(pn);
                out[25] = static_cast<u8>(pn >> 8);
                out[26] = 0;
                out[27] = 0x20;
                out[28] = static_cast<u8>(pn >> 16);
                out[29] = static_cast<u8>(pn >> 24);
                out[30] = static_cast<u8>(pn >> 32);
                out[31] = static_cast<u8>(pn >> 40);
            }

            // LLC/SNAP carries the Ethernet type.
            out[header_len + 0] = 0xaa;
            out[header_len + 1] = 0xaa;
            out[header_len + 2] = 0x03;
            out[header_len + 3] = 0x00;
            out[header_len + 4] = 0x00;
            out[header_len + 5] = 0x00;
            out[header_len + 6] = eth[12];
            out[header_len + 7] = eth[13];

            const usz payload = request.length - 14;

            if (payload_off + payload > sizeof _tx_frame) {
                _netdev.tx().complete(request, -EIO);
                continue;
            }

            for (usz index = 0; index < payload; ++index) {
                out[payload_off + index] = eth[14 + index];
            }

            const usz frame_len = payload_off + payload;
            const u32 rate      = _current.channel > 14 ? 0x400du : 0x820au;
            u32       slot      = 0;

            if (!_tx.send_frame(span<const u8>(out, frame_len), 0, rate, open ? 0 : 0x02,
                                open ? nullptr : _pairwise_key, &slot)) {
                _netdev.tx().complete(request, -EIO);
                continue;
            }

            if (slot < tx_queue::slots) {
                _pending_data_tx[slot].request = request;
                _pending_data_tx[slot].used    = true;
            }
            else {
                _netdev.tx().complete(request, -EIO);
                continue;
            }
        }
    }

    void driver::handle_tx_response(const rx_packet& packet) {
        if (packet.payload_length < 44)
            return;

        const u8* r = packet.payload;

        const u32 slot = r[24];

        if (slot >= tx_queue::slots || !_pending_data_tx[slot].used)
            return;

        const u16  status = static_cast<u16>(r[36]) | static_cast<u16>(r[37]) << 8;
        const bool ok     = (status & 0xff) == 1 || (status & 0xff) == 2;

        _pending_data_tx[slot].used = false;

        astia::net::tx_request request = _pending_data_tx[slot].request;

        _pending_data_tx[slot].request = {};

        _netdev.tx().complete(request, ok ? 0 : -EIO);
    }

    void driver::handle_rx_data(const rx_packet& packet) {
        if (packet.payload_length < 4 + 24 + 4)
            return;

        const u8* payload = packet.payload;

        const usz flen = static_cast<usz>(payload[0]) | static_cast<usz>(payload[1]) << 8;

        if (flen < 24 || 4 + flen + 4 > packet.payload_length)
            return;

        const u8* frame = payload + 4;
        const u8* sp    = payload + 4 + flen;

        const u32 status = static_cast<u32>(sp[0]) | static_cast<u32>(sp[1]) << 8 |
                           static_cast<u32>(sp[2]) << 16 | static_cast<u32>(sp[3]) << 24;

        const u8 fc0 = frame[0];
        const u8 fc1 = frame[1];

        if ((fc0 & 0x0c) != 0x08 || (fc1 & 0x03) != 0x02)
            return;

        if ((fc0 & 0x40) != 0) // null-data subtype
            return;

        if ((status & 0x3) != 0x3)
            return;

        const bool protected_frame = (fc1 & 0x40) != 0;
        if (protected_frame) {
            if ((status & 0x700) != 0x200 || (status & 0x40) == 0)
                return;
        }

        usz hdr_len = 24;

        if ((fc0 & 0x80) != 0)
            hdr_len += 2; // QoS control

        if ((fc1 & 0x80) != 0)
            hdr_len += 4; // HT control

        if (protected_frame)
            hdr_len += 8; // CCMP header

        if (hdr_len + 8 > flen)
            return;

        const u8* llc = frame + hdr_len;

        if (llc[0] != 0xaa || llc[1] != 0xaa || llc[2] != 0x03 || llc[3] != 0x00 ||
            llc[4] != 0x00 || llc[5] != 0x00)
            return;

        const usz data_len = flen - hdr_len - 8;

        if (data_len == 0 || data_len > 1500)
            return;

        u8* out = _rx_frame;

        // AP -> STA (FromDS): A1 is the DA, A3 is the SA.
        for (usz index = 0; index < 6; ++index) {
            out[index]     = frame[4 + index];
            out[6 + index] = frame[16 + index];
        }

        out[12] = llc[6];
        out[13] = llc[7];

        for (usz index = 0; index < data_len; ++index) {
            out[14 + index] = llc[8 + index];
        }

        astia::net::packet_view view{};

        view.first       = span<const u8>(out, 14 + data_len);
        view.length      = static_cast<u32>(14 + data_len);
        view.wire_length = view.length;

        _netdev.dispatch_rx(view);
    }

    astia::core::task<bool> driver::send_phy_context(u8 action, u8 band, u8 channel) {
        u8 payload[36]{};

        payload[4]    = action;
        payload[0x10] = band;
        payload[0x11] = channel;
        payload[0x12] = 0; // IWL_PHY_CHANNEL_MODE20
        payload[0x13] = 0; // ctrl pos

        const u32 txchain = 3;
        const u32 rxchain = (3u << 1) | (1u << 10) | (1u << 12);

        payload[0x14] = static_cast<u8>(txchain);
        payload[0x18] = static_cast<u8>(rxchain);
        payload[0x19] = static_cast<u8>(rxchain >> 8);

        co_return (
            co_await send_mvm_command(0x08, 0x1, span<const u8>(payload, sizeof payload)))
            .value_or(false);
    }

    bool driver::send_auth_frame(const scan_bss& target) {
        u8 frame[30]{};

        frame[0] = 0xb0; // authentication (open system)
        frame[1] = 0x00;
        frame[2] = 0x3a;
        frame[3] = 0x01;

        for (usz index = 0; index < 6; ++index) {
            frame[4 + index]  = target.bssid[index];
            frame[10 + index] = _mac[index];
            frame[16 + index] = target.bssid[index];
        }

        frame[22] = 0xc0;
        frame[23] = 0x00;

        // Body: auth algorithm 0 (open), transaction 1, status 0.
        frame[24] = 0x00;
        frame[25] = 0x00;
        frame[26] = 0x01;
        frame[27] = 0x00;
        frame[28] = 0x00;
        frame[29] = 0x00;

        // Old (v1) rate format, antenna A: 2.4 GHz CCK 1 Mbps, 5 GHz OFDM
        // 6 Mbps (CCK is not valid above 2.4 GHz).
        const u32 rate = target.channel > 14 ? 0x400du : 0x820au;

        return _tx.send_mgmt(span<const u8>(frame, sizeof frame), 0, rate);
    }

    bool driver::send_assoc_frame(const scan_bss& target) {
        u8  frame[256]{};
        usz pos = 0;

        frame[0] = 0x00; // association request
        frame[1] = 0x00;
        frame[2] = 0x3a;
        frame[3] = 0x01;

        for (usz index = 0; index < 6; ++index) {
            frame[4 + index]  = target.bssid[index];
            frame[10 + index] = _mac[index];
            frame[16 + index] = target.bssid[index];
        }

        frame[22] = 0xd0;
        frame[23] = 0x00;

        pos = 24;

        const u16 capability =
            static_cast<u16>(0x0421 | 0x0010 | (target.channel <= 14 ? 0x1000 : 0));

        frame[pos++] = static_cast<u8>(capability);
        frame[pos++] = static_cast<u8>(capability >> 8);
        frame[pos++] = 10; // listen interval
        frame[pos++] = 0;

        frame[pos++] = 0; // SSID
        frame[pos++] = target.ssid_length;

        for (usz index = 0; index < target.ssid_length; ++index) {
            frame[pos++] = target.ssid[index];
        }

        if (target.channel <= 14) {
            static constexpr u8 rates_24[] = {
                1,    8, 0x02, 0x04, 0x0b, 0x16, 0x0c, 0x12, 0x18, 0x24,
                0x32, 4, 0x30, 0x48, 0x60, 0x6c, 0x21, 2,    0x00, 0x16,
            };

            for (usz index = 0; index < sizeof rates_24; ++index) {
                frame[pos++] = rates_24[index];
            }

            if (target.cipher != 0) {
                static constexpr u8 rsn_ccmp_psk[] = {
                    0x30, 20,   1,    0, 0x00, 0x0f, 0xac, 0x04, 1,    0,    0x00,
                    0x0f, 0xac, 0x04, 1, 0,    0x00, 0x0f, 0xac, 0x02, 0x8c, 0x00,
                };

                for (usz index = 0; index < sizeof rsn_ccmp_psk; ++index) {
                    frame[pos++] = rsn_ccmp_psk[index];
                }
            }

            static constexpr u8 ht_and_caps[] = {
                0x2d, 26,   0xe7, 0x11, 0x17, 0xff, 0xff, 0x00, 0x00, 0x00, 0x00, 0x00,
                0x00, 0x00, 0x00, 0x2c, 0x01, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                0x00, 0x00, 0x00, 0x00, 0x7f, 10,   0x04, 0x00, 0xca, 0x02, 0x01, 0x40,
                0x00, 0xc0, 0x01, 0x21, 0x46, 5,    0x71, 0x00, 0x00, 0x00, 0x00, 0x3b,
                22,   0x51, 0x51, 0x53, 0x54, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79,
                0x7a, 0x7b, 0x7c, 0x7d, 0x7e, 0x7f, 0x80, 0x81, 0x00, 0x82, 0x80, 0xdd,
                7,    0x00, 0x50, 0xf2, 0x02, 0x00, 0x01, 0x00,
            };

            for (usz index = 0; index < sizeof ht_and_caps; ++index) {
                frame[pos++] = ht_and_caps[index];
            }
        }
        else {
            static constexpr u8 rates_5[] = {
                1, 8, 0x8c, 0x12, 0x98, 0x24, 0xb0, 0x48, 0x60, 0x6c,
            };

            for (usz index = 0; index < sizeof rates_5; ++index) {
                frame[pos++] = rates_5[index];
            }

            if (target.cipher != 0) {
                static constexpr u8 rsn_ccmp_psk[] = {
                    0x30, 20,   1,    0, 0x00, 0x0f, 0xac, 0x04, 1,    0,    0x00,
                    0x0f, 0xac, 0x04, 1, 0,    0x00, 0x0f, 0xac, 0x02, 0x8c, 0x00,
                };

                for (usz index = 0; index < sizeof rsn_ccmp_psk; ++index) {
                    frame[pos++] = rsn_ccmp_psk[index];
                }
            }
        }

        const u32 rate = target.channel > 14 ? 0x400du : 0x820au;

        return _tx.send_mgmt(span<const u8>(frame, pos), 0, rate);
    }

    bool driver::start_scan() {
        if (astia::atomic_ref<u8>(_connect_running).load(astia::memory_order::acquire) !=
            0)
            return false;

        if (astia::atomic_ref<u8>(_scan_running)
                .exchange(1, astia::memory_order::acq_rel) != 0)
            return true;

        astia::atomic_ref<u8>(_scan_cancel).store(0, astia::memory_order::release);

        auto spawned = astia::core::det_task::then(run_scan_async(), [this](auto) {
            astia::atomic_ref<u8>(_scan_running).store(0, astia::memory_order::release);
        });

        if (!spawned.started) {
            astia::atomic_ref<u8>(_scan_running).store(0, astia::memory_order::release);

            return false;
        }

        return true;
    }

    astia::core::task<bool> driver::run_scan_async() {
        // Let the netlink request return before any hardware work; scanning
        // then proceeds asynchronously from the timer/scheduler context.
        co_await astia::core::delay(1);

        // Results accumulate across scans (deduped by BSSID) so repeated
        // scans cover APs missed by the short per-channel dwell.
        u8  scan_cfg_payload[160];
        usz cfg_length = 0;

        const mvm_command_desc scan_cfg{0x0c, 0x1, "SCAN_CFG"};

        if (!mvm_step_payload(scan_cfg, scan_cfg_payload, sizeof scan_cfg_payload,
                              cfg_length, nullptr, nullptr))
            co_return false;

        if (!(co_await send_mvm_command(0x0c, 0x1,
                                        span<const u8>(scan_cfg_payload, cfg_length)))
                 .value_or(false))
            co_return false;

        if (astia::atomic_ref<u8>(_scan_cancel).load(astia::memory_order::acquire) != 0)
            co_return true;

        // The capture holds the complete hcmd array; the driver adds the
        // header itself, so send only the payload after it.  The GT capture
        // was a passive scan (general_flags bit 3) with adaptive dwell, which
        // with 10 TU active dwell misses most beacons; make it active and give
        // active dwell more time.
        constexpr usz scan_header_bytes = 8;
        u8            scan_request[sizeof gt_scan::request]{};

        for (usz index = 0; index < sizeof gt_scan::request; ++index) {
            scan_request[index] = gt_scan::request[index];
        }

        // Payload offsets (after the 8-byte host command header):
        //   p12 general_flags: clear PASSIVE (BIT(3))
        //   p16 active_dwell:  10 -> 30
        //   p44 channel_flags: clear EBS flags (0x07 -> 0x00)
        scan_request[scan_header_bytes + 12] =
            static_cast<u8>(scan_request[scan_header_bytes + 12] & ~u8{0x08});
        scan_request[scan_header_bytes + 13] = 0; // clear ADAPTIVE_DWELL
        scan_request[scan_header_bytes + 16] = 30;
        scan_request[scan_header_bytes + 44] = 0;

        if (!_tx.send(0x0d, 0x1,
                      span<const u8>(scan_request + scan_header_bytes,
                                     sizeof scan_request - scan_header_bytes)))
            co_return false;

        const span<u8> scratch(static_cast<u8*>(_rx_scratch.data()),
                               _rx_scratch.pages() * astia::mm::heap::page_bytes);
        rx_packet      pkt;

        bool accepted = false;
        bool complete = false;
        bool canceled = false;

        for (u32 waited = 0; waited < 8000000 && !complete; waited += 2000) {
            if (astia::atomic_ref<u8>(_scan_cancel).load(astia::memory_order::acquire) !=
                0) {
                canceled = true;

                break;
            }

            while (_rx.next_frame(scratch, pkt)) {
                if (pkt.cmd == 0x0d && pkt.group == 0x1) {
                    accepted = true;
                }
                else if (pkt.cmd == 0xc1 && pkt.group == 0x0) {
                    astia::arch::interrupt_spinlock_guard guard(_scan_lock);

                    _scan.add_mpdu(pkt.payload, pkt.payload_length);
                }
                else if ((pkt.cmd == 0x0f || pkt.cmd == 0xb5) && pkt.group == 0x0) {
                    complete = true;
                }
                else if (pkt.cmd != 0xc0 && pkt.group == 0x0) {
                    logs::info("scan notif cmd=%x group=%x len=%u",
                               static_cast<unsigned>(pkt.cmd),
                               static_cast<unsigned>(pkt.group),
                               static_cast<unsigned>(pkt.payload_length));
                }
            }

            co_await astia::core::delay(2'000'000);
        }

        logs::info("scan done accepted=%d complete=%d canceled=%d bss=%u",
                   accepted ? 1 : 0, complete ? 1 : 0, canceled ? 1 : 0,
                   static_cast<unsigned>(_scan.count()));

        for (usz index = 0; index < _scan.count(); ++index) {
            const scan_bss& bss = _scan.at(index);

            u32 words[8]{};

            for (usz byte = 0; byte < scan_ssid_max; ++byte) {
                words[byte / 4] |= static_cast<u32>(bss.ssid[byte]) << ((byte % 4) * 8);
            }

            logs::info(
                "scan bss %u len=%u %x %x %x %x %x %x %x %x ch=%u sec=%u akm=%u "
                "bssid=%x:%x:%x:%x:%x:%x",
                static_cast<unsigned>(index), static_cast<unsigned>(bss.ssid_length),
                static_cast<unsigned>(words[0]), static_cast<unsigned>(words[1]),
                static_cast<unsigned>(words[2]), static_cast<unsigned>(words[3]),
                static_cast<unsigned>(words[4]), static_cast<unsigned>(words[5]),
                static_cast<unsigned>(words[6]), static_cast<unsigned>(words[7]),
                static_cast<unsigned>(bss.channel), static_cast<unsigned>(bss.cipher),
                static_cast<unsigned>(bss.akm), static_cast<unsigned>(bss.bssid[0]),
                static_cast<unsigned>(bss.bssid[1]), static_cast<unsigned>(bss.bssid[2]),
                static_cast<unsigned>(bss.bssid[3]), static_cast<unsigned>(bss.bssid[4]),
                static_cast<unsigned>(bss.bssid[5]));
        }

        astia::log::flush();

        co_return accepted;
    }

    usz driver::copy_scan_results(astia::wifi::bss_info* out, usz capacity) const {
        if (out == nullptr)
            return 0;

        const astia::arch::interrupt_spinlock_guard guard(_scan_lock);

        const usz count = _scan.count() < capacity ? _scan.count() : capacity;

        for (usz index = 0; index < count; ++index) {
            const scan_bss&        source = _scan.at(index);
            astia::wifi::bss_info& target = out[index];

            target = {};

            for (usz byte = 0;
                 byte < astia::wifi::bssid_bytes && byte < sizeof source.bssid; ++byte) {
                target.bssid[byte] = source.bssid[byte];
            }

            for (usz byte = 0; byte < source.ssid_length && byte < astia::wifi::ssid_max;
                 ++byte) {
                target.ssid[byte] = source.ssid[byte];
            }

            target.ssid_length = source.ssid_length;
            target.channel     = source.channel;
            target.signal      = source.signal;
            target.cipher      = source.cipher != 0 ? astia::wifi::security::wpa2_psk
                                                    : astia::wifi::security::open;
        }

        return count;
    }

    astia::core::task<astia::i64> driver::probe(const astia::hw::device_info& info) {
        const auto* pci = astia::hw::pci_device_info::get(info);

        if (pci == nullptr || _pci != nullptr)
            co_return -ENODEV;

        astia::hw::pci_device* stable = pci_devices().find(pci->device().bdf);
        if (stable == nullptr)
            co_return -ENODEV;

        if (!astia::hw::pci_enable_memory(*stable) ||
            !astia::hw::pci_enable_bus_master(stable))
            co_return -EIO;

        _bus_master = true;
        _pci        = stable;

        if (!_bar.acquire(*stable, 0)) {
            detach();

            co_return -EIO;
        }

        _platform.attach(_bar);

        const astia::hw::pci_bar& bar = stable->bars[0];

        logs::info("bar0 present=%d io=%d addr=%llx size=%llx mapped=%llx "
                   "region_base=%llx region_len=%llx",
                   bar.present ? 1 : 0, bar.io ? 1 : 0,
                   static_cast<unsigned long long>(bar.address),
                   static_cast<unsigned long long>(bar.size),
                   static_cast<unsigned long long>(bar.mapped),
                   static_cast<unsigned long long>(_bar.base()),
                   static_cast<unsigned long long>(_bar.length()));
        logs::info("bar0 pci_command=%x bus_master=%d hw_if_enable=%d",
                   static_cast<unsigned>(stable->command),
                   stable->bus_master_enabled ? 1 : 0,
                   (stable->command & 2u) != 0 ? 1 : 0);
        logs::info("bar0 mapped hw_rev=%x hw_if=%x gp_cntrl=%x gio=%x",
                   static_cast<unsigned>(_link.read(csr_hw_rev)),
                   static_cast<unsigned>(_link.read(csr_hw_if_config)),
                   static_cast<unsigned>(_link.read(csr_gp_cntrl)),
                   static_cast<unsigned>(_link.read(csr_gio)));
        astia::log::flush();

        // The legacy EEPROM/OTP host interface is not wired on this device
        // (all three registers read the unpopulated-register pattern), so
        // only read them: issuing an EEPROM command can stall the bus.
        {
            logs::info("otp csr otp_gp=%x eeprom_gp=%x eeprom_reg=%x",
                       static_cast<unsigned>(_link.read(csr_otp_gp)),
                       static_cast<unsigned>(_link.read(csr_eeprom_gp)),
                       static_cast<unsigned>(_link.read(csr_eeprom_reg)));
            astia::log::flush();
        }

        log_device_state("probe");
        log_power_state("probe");

        // Linux's 8265 probe does not issue an FLR; the stop/quiesce sequence
        // below handles warm state and clear_dccm_on_start resets the CPU.
        constexpr bool use_flr = false;
        if constexpr (use_flr)
            (void) (co_await flr_reset()).value_or(false);

        // The FLR is not physically delivered under vfio (verified: the
        // DCCM signature survives it), so a previously running uCode may
        // still own the MAC.  Stop the master and reset the MAC before
        // taking over, exactly like the hand-off stop does.
        constexpr bool stop_before_start = true;
        if constexpr (stop_before_start) {
            // Complete device stop (iwl_trans_stop_device shape): the FLR is
            // not a reliable reset under vfio, so quiesce DMA and the MAC.
            (void) (co_await _link.prepare_card_hw()).value_or(false);
            (void) (co_await _link.apm_init()).value_or(false);

            _link.write(csr_int_mask, 0);
            _link.write(csr_int, 0xffffffff);

            if (_link.grab_nic_access()) {
                _link.write_prph(scd_txfact, 0);
                _link.write_prph(scd_en_ctrl, 0);
                _link.release_nic_access();
            }

            (void) (co_await _link.stop_fh_dma()).value_or(false);
            _link.clear_bits(csr_gp_cntrl, gp_cntrl_mac_access_req);
            (void) _link.apm_stop_master();
            co_await _link.sw_reset();
            _link.clear_bits(csr_gp_cntrl, gp_cntrl_init_done);
            co_await _link.sw_reset();
            co_await astia::core::delay(5000000ull);
        }

        const bool prepared = (co_await _link.prepare_card_hw()).value_or(false);

        logs::info("prepare_card_hw=%d hw_if=%x gp_cntrl=%x", prepared ? 1 : 0,
                   static_cast<unsigned>(_link.read(csr_hw_if_config)),
                   static_cast<unsigned>(_link.read(csr_gp_cntrl)));
        astia::log::flush();

        const bool apm = prepared && (co_await _link.apm_init()).value_or(false);

        // Hold the CPU in reset and clear DCCM: the FLR is not a reliable
        // reset under vfio and the previous uCode's state otherwise leaks
        // into this boot.  The firmware load repopulates DCCM afterwards.
        constexpr bool clear_dccm_on_start = true;

        if constexpr (clear_dccm_on_start) {
            if (!_link.grab_nic_access()) {
                logs::error("takeover failed: NIC access");
                detach();

                co_return -EIO;
            }

            _link.write_prph(prph_release_cpu_reset, 0);

            u32  zeros[64]{};
            bool ok = true;

            for (u32 address = 0x800000; address < 0x820000 && ok; address += 0x100) {
                ok = _link.write_mem(address, zeros, 64);
            }

            // Verify the clear at known-readable points while reset is held.
            const u32 check_points[] = {0x800000, 0x800010, 0x816edc};

            for (u32 address : check_points) {
                u32 value = 0;

                if (!_link.read_mem(address, &value, 1) || value != 0)
                    ok = false;
            }

            _link.write_prph(prph_release_cpu_reset, release_cpu_reset_bit);
            _link.release_nic_access();

            logs::info("dccm cleared=%d", ok ? 1 : 0);
            astia::log::flush();

            if (!ok) {
                logs::error("takeover failed: dccm clear");
                detach();

                co_return -EIO;
            }
        }

        logs::info("apm_init=%d", apm ? 1 : 0);
        astia::log::flush();

        if (!apm) {
            logs::error("bring-up failed");
            detach();

            co_return -EIO;
        }

        if (!_rx.init()) {
            logs::error("rx queue init failed");
            detach();

            co_return -EIO;
        }

        logs::info("rx queue ready");
        astia::log::flush();

        if (!_tx.init()) {
            logs::error("command queue init failed");
            detach();

            co_return -EIO;
        }

        logs::info("command queue ready");
        astia::log::flush();

        if (!_nvm_data.allocate(16, true) || !_rx_scratch.allocate(16, true)) {
            logs::error("rx scratch allocation failed");
            detach();

            co_return -ENOMEM;
        }

        if (!_keep_warm.allocate(1, true)) {
            logs::error("keep-warm allocation failed");
            detach();

            co_return -ENOMEM;
        }

        _link.write(fh_kw_mem_addr, static_cast<astia::u32>(_keep_warm.physical() >> 4));

        if (_link.grab_nic_access()) {
            // Set bits only: the hardware already enables FIFO bits here.
            _link.write_prph(scd_gp_ctrl, _link.read_prph(scd_gp_ctrl) |
                                              scd_gp_ctrl_auto_active |
                                              scd_gp_ctrl_enable_31q);
            _link.release_nic_access();
        }

        logs::info("keep-warm ready");
        astia::log::flush();

        logs::info("8265 ready hw_rev=%x", static_cast<unsigned>(_link.read(csr_hw_rev)));

        astia::mm::dma_buffer raw;

        if (!raw.allocate((firmware_max_bytes + astia::mm::heap::page_bytes - 1) /
                              astia::mm::heap::page_bytes,
                          true)) {
            logs::error("firmware buffer allocation failed");
            detach();

            co_return -ENOMEM;
        }

        const auto read_result = co_await astia::module::read_registered(
            firmware_path, raw.data(), static_cast<astia::u32>(firmware_max_bytes), 0);

        const astia::i64 loaded = read_result ? read_result.value : 0;

        if (loaded <= 0) {
            logs::error("firmware read failed rc=%d", static_cast<int>(loaded));
            detach();

            co_return -ENOENT;
        }

        firmware             parsed;
        const firmware_error parse_error = parse_firmware(
            astia::span<const astia::u8>(static_cast<astia::u8*>(raw.data()),
                                         static_cast<astia::usz>(loaded)),
            parsed);

        if (parse_error != firmware_error::none) {
            logs::error("firmware parse failed: %s", firmware_error_name(parse_error));
            detach();

            co_return -EINVAL;
        }

        mvm_calibration calibration;

        {
            astia::mm::dma_buffer stored;

            if (stored.allocate(4, true)) {
                const auto stash_result = co_await astia::module::read_registered(
                    calibration_path, stored.data(),
                    static_cast<astia::u32>(stored.pages() * astia::mm::heap::page_bytes),
                    0);
                const astia::i64 stash_bytes = stash_result ? stash_result.value : 0;

                if (stash_bytes > 0 &&
                    calibration_restore(astia::span<const astia::u8>(
                                            static_cast<astia::u8*>(stored.data()),
                                            static_cast<astia::usz>(stash_bytes)),
                                        calibration))
                    logs::info("calibration nvm=%u phy_db=%u",
                               static_cast<unsigned>(calibration.nvm_count),
                               static_cast<unsigned>(calibration.section_count));
            }
        }

        _link.enable_fw_load();

        logs::info("fw load armed gp_cntrl=%x gp1=%x",
                   static_cast<unsigned>(_link.read(csr_gp_cntrl)),
                   static_cast<unsigned>(_link.read(csr_ucode_drv_gp1)));
        astia::log::flush();

        kernel_dma_allocator dma;
        firmware_loader      loader(_link, dma);

        // Variant: skip the init stage entirely and let the ground-truth
        // iwlwifi init (run before this VM) leave the device state that the
        // runtime image expects.
        constexpr bool run_init_stage = true;

        if constexpr (run_init_stage) {
            // Stage one: boot the INIT image, like iwlmvm's first
            // iwl_mvm_load_ucode_wait_alive(IWL_UCODE_INIT).
            if (!(co_await loader.load(parsed.init)).value_or(false)) {
                logs::error("init firmware upload failed");
                detach();

                co_return -EIO;
            }

            logs::info("init firmware uploaded sections=%u",
                       static_cast<unsigned>(parsed.init.count));
            astia::log::flush();

            // The init uCode raises ALIVE as soon as the final load-status
            // write lands; CSR_INT bit 0 is sticky, so do not clear it here.
            alive_data init_alive;

            if (!(co_await _link.wait_alive()).value_or(false) ||
                !(co_await collect_alive(init_alive)).value_or(false)) {
                // The uCode's context record lives at a fixed address in DCCM,
                // which survives the crash.  MAC access is not granted while the
                // crashed uCode holds the clock gated, so re-power the MAC the
                // same way the hand-off start does before reading it.
                (void) (co_await _link.prepare_card_hw()).value_or(false);
                (void) (co_await _link.apm_init()).value_or(false);
                (void) (co_await _link.prepare_card_hw()).value_or(false);

                if (_link.grab_nic_access()) {
                    astia::u32 words[32]{};

                    if (_link.read_mem(0x813a6c, words, 32)) {
                        for (astia::usz base = 0; base < 32; base += 8) {
                            logs::info("noalive err%u=%x %x %x %x %x %x %x %x",
                                       static_cast<unsigned>(base),
                                       static_cast<unsigned>(words[base]),
                                       static_cast<unsigned>(words[base + 1]),
                                       static_cast<unsigned>(words[base + 2]),
                                       static_cast<unsigned>(words[base + 3]),
                                       static_cast<unsigned>(words[base + 4]),
                                       static_cast<unsigned>(words[base + 5]),
                                       static_cast<unsigned>(words[base + 6]),
                                       static_cast<unsigned>(words[base + 7]));
                        }
                    }

                    _link.release_nic_access();
                    astia::log::flush();
                }

                logs::error("init firmware did not signal ALIVE");
                detach();

                co_return -EIO;
            }

            logs::info("init alive status=%x scd=%x log=%x",
                       static_cast<unsigned>(init_alive.status),
                       static_cast<unsigned>(init_alive.scd_base),
                       static_cast<unsigned>(init_alive.log_event_table));
            astia::log::flush();

            // The init ALIVE carries the uCode's error event table address.
            // Dumping it before and after the calibration attempt shows which
            // entries the uCode writes while it is running (or stuck).
            dump_error_table("alive", init_alive.error_event_table);

            // Variant: send TX_ANT before any NVM read to see whether the NVM
            // sequence is what poisons the uCode.
            constexpr bool ant_before_nvm = false;
            if constexpr (ant_before_nvm) {
                u8 mvm_command[32];

                build_tx_ant_cmd(3, mvm_command);

                const bool early_ant =
                    (co_await send_mvm_command(
                         hcmd_tx_ant, 0x0, span<const u8>(mvm_command, tx_ant_cmd_bytes)))
                        .value_or(false);

                logs::info("early ant=%d", early_ant ? 1 : 0);
                dump_error_table("early-ant", init_alive.error_event_table);
            }

            (void) _tx.start(init_alive.scd_base);

            _link.write(csr_mac_shadow_reg_ctrl,
                        _link.read(csr_mac_shadow_reg_ctrl) | mac_shadow_reg_enable);

            // Drain anything the init image reported right after ALIVE, before
            // the first host command consumes it.
            {
                const span<u8> scratch(static_cast<u8*>(_rx_scratch.data()),
                                       _rx_scratch.pages() * astia::mm::heap::page_bytes);
                rx_packet      notification;

                while (_rx.next_frame(scratch, notification)) {
                    log_notification(notification);
                }

                astia::log::flush();
            }

            // The init image's NVM cache is empty on this card (every
            // NVM_ACCESS read returns status 0x100), so seed it with the NVM
            // captured from stock iwlwifi on the same 8265 through NVM_ACCESS
            // writes before the calibration commands.  This is the path
            // iwlwifi uses for external NVM files (iwl_mvm_load_nvm_to_nic).
            // Off by default: the init image answers the first write with
            // status 0x1000 and stops serving the queue afterwards.
            constexpr bool seed_nvm_from_gt = false;
            if constexpr (seed_nvm_from_gt) {
                for (const gt_nvm::section& source : gt_nvm::sections) {
                    u16  offset = 0;
                    u16  status = 0;
                    bool ok     = true;

                    while (offset < source.size) {
                        const usz remaining = source.size - offset;
                        const usz chunk     = remaining < 240 ? remaining : 240;

                        if (!(co_await write_nvm(
                                  source.type, offset,
                                  span<const u8>(source.data + offset, chunk), status))
                                 .value_or(false) ||
                            status != 0) {
                            ok = false;

                            break;
                        }

                        offset = static_cast<u16>(offset + chunk);
                    }

                    logs::info("nvm seed %u ok=%d wrote=%u st=%u",
                               static_cast<unsigned>(source.type), ok ? 1 : 0,
                               static_cast<unsigned>(offset),
                               static_cast<unsigned>(status));
                    astia::log::flush();
                }
            }

            // Compare the MAC registers the OTP gate consults with the values
            // read from the GT VM (0xA04C80=0xff, 0xA04CCC=0xffffffff).
            if (_link.grab_nic_access()) {
                logs::info(
                    "gate a38000=%x a38004=%x a04c80=%x a04ccc=%x a2c2c0=%x a2c1c0=%x",
                    static_cast<unsigned>(_link.read_prph(0xa38000)),
                    static_cast<unsigned>(_link.read_prph(0xa38004)),
                    static_cast<unsigned>(_link.read_prph(0xa04c80)),
                    static_cast<unsigned>(_link.read_prph(0xa04ccc)),
                    static_cast<unsigned>(_link.read_prph(0xa2c2c0)),
                    static_cast<unsigned>(_link.read_prph(0xa2c1c0)));
                _link.release_nic_access();
                astia::log::flush();
            }

            // NVM builder state: counts at 0x457240, layout at 0x455ca0, the
            // cache entries at 0x80df28, the bump allocator and the OTP window.
            constexpr bool dump_nvm_state = false;

            {
                const auto probe_nvm = [this](const char* tag) {
                    const bool had_access = _link.nic_awake();

                    if (!had_access && !_link.grab_nic_access()) {
                        logs::info("nvm %s no access", tag);

                        return;
                    }

                    u32 counts[4] = {};
                    u32 layout[8] = {};
                    u32 allocator = 0;

                    (void) _link.read_mem(0x457240, counts, 4);
                    (void) _link.read_mem(0x455ca0, layout, 8);
                    (void) _link.read_mem(0x81400c, &allocator, 1);

                    logs::info("nvm %s counts=%x %x %x %x alloc=%x", tag,
                               static_cast<unsigned>(counts[0]),
                               static_cast<unsigned>(counts[1]),
                               static_cast<unsigned>(counts[2]),
                               static_cast<unsigned>(counts[3]),
                               static_cast<unsigned>(allocator));
                    logs::info("nvm %s layout=%x %x %x %x %x %x %x %x", tag,
                               static_cast<unsigned>(layout[0]),
                               static_cast<unsigned>(layout[1]),
                               static_cast<unsigned>(layout[2]),
                               static_cast<unsigned>(layout[3]),
                               static_cast<unsigned>(layout[4]),
                               static_cast<unsigned>(layout[5]),
                               static_cast<unsigned>(layout[6]),
                               static_cast<unsigned>(layout[7]));

                    for (u32 bank = 0; bank < 4; ++bank) {
                        for (u16 section = 0; section < 16; ++section) {
                            u32 entry[5] = {};

                            (void) _link.read_mem(
                                0x80df28 + bank * 0x140 + section * 0x14, entry, 5);

                            if (entry[1] == 0)
                                continue;

                            u32 head[2] = {};

                            (void) _link.read_mem(entry[1], head, 2);

                            logs::info(
                                "nvm %s b%u s%u type=%x off=%x ptr=%x len=%x fl=%x "
                                "data=%x %x",
                                tag, static_cast<unsigned>(bank),
                                static_cast<unsigned>(section),
                                static_cast<unsigned>(entry[0] & 0xffff),
                                static_cast<unsigned>(entry[0] >> 16),
                                static_cast<unsigned>(entry[1]),
                                static_cast<unsigned>(entry[2] & 0xffff),
                                static_cast<unsigned>(entry[3] & 0xffff),
                                static_cast<unsigned>(head[0]),
                                static_cast<unsigned>(head[1]));
                        }
                    }

                    logs::info("nvm %s otp 20800=%x 2b800=%x 2b804=%x 2b808=%x", tag,
                               static_cast<unsigned>(_link.read_prph(0xa20800)),
                               static_cast<unsigned>(_link.read_prph(0xa2b800)),
                               static_cast<unsigned>(_link.read_prph(0xa2b804)),
                               static_cast<unsigned>(_link.read_prph(0xa2b808)));

                    if (!had_access)
                        _link.release_nic_access();

                    astia::log::flush();
                };

                if constexpr (dump_nvm_state)
                    probe_nvm("pre");
            }

            // The init image's OTP read into the NVM cache may still be running
            // when the host's first NVM_ACCESS arrives (iwlwifi does more host
            // work between ALIVE and its first NVM read than we do).  Give the
            // uCode time to finish before the read sequence.
            co_await astia::core::delay(200000000ull);

            // iwl_nvm_init: read the NVM sections from the init image before
            // triggering calibration.  The init image has its own NVM cache, so
            // this host-side read is optional; when the reads return status 0x100
            // they may also poison the command queue.
            constexpr bool read_init_nvm = false;

            // Variant: rebuild the cache from OTP (target 1) before the first
            // read, to test whether the rebuild path works at all.
            constexpr bool rebuild_before_read = false;

            if constexpr (rebuild_before_read) {
                u8  small[8]{};
                u16 roff = 0, ret = 0, ssize = 0, st = 0;

                const bool rebuild_ok =
                    (co_await read_nvm(1, 0, 4, span<u8>(small, sizeof small), roff, ret,
                                       ssize, st, 1))
                        .value_or(false);

                logs::info("nvm rebuild-first ok=%d st=%x", rebuild_ok ? 1 : 0,
                           static_cast<unsigned>(st));
                astia::log::flush();
            }

            if constexpr (read_init_nvm) {
                const span<u8> section_data(static_cast<u8*>(_nvm_data.data()),
                                            _nvm_data.pages() *
                                                astia::mm::heap::page_bytes);

                const u16 sections[] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12};

                {
                    for (u32 scan = 0x80de00; scan < 0x80e200; scan += 0x100) {
                        u32 scan_words[64]{};

                        if (!_link.read_mem(scan, scan_words, 64)) {
                            logs::info("scan %x FAILED", static_cast<unsigned>(scan));
                            continue;
                        }

                        for (usz index = 0; index < 64; ++index) {
                            if (scan_words[index] != 0)
                                logs::info("scan %x=%x",
                                           static_cast<unsigned>(scan + index * 4),
                                           static_cast<unsigned>(scan_words[index]));
                        }
                    }

                    astia::log::flush();
                }

                for (u16 section : sections) {
                    u32 total = 0;

                    const bool ok =
                        (co_await read_nvm_section(section, section_data, total))
                            .value_or(false);

                    u32 first = 0;

                    if (total >= 4)
                        first = static_cast<u32>(section_data[0]) |
                                static_cast<u32>(section_data[1]) << 8 |
                                static_cast<u32>(section_data[2]) << 16 |
                                static_cast<u32>(section_data[3]) << 24;

                    u32 entry[5]{};
                    u32 bump = 0;

                    (void) _link.read_mem(0x80df28 + section * 0x14, entry, 5);
                    (void) _link.read_mem(0x81400c, &bump, 1);

                    logs::info(
                        "init nvm %u ok=%d total=%u first=%x entry=%x %x %x %x %x "
                        "bump=%x",
                        static_cast<unsigned>(section), ok ? 1 : 0,
                        static_cast<unsigned>(total), static_cast<unsigned>(first),
                        static_cast<unsigned>(entry[0]), static_cast<unsigned>(entry[1]),
                        static_cast<unsigned>(entry[2]), static_cast<unsigned>(entry[3]),
                        static_cast<unsigned>(entry[4]), static_cast<unsigned>(bump));
                    astia::log::flush();

                    // Variant: send NVM_ACCESS_COMPLETE (0x88 subcmd 0) between
                    // reads - the command iwlwifi sends after its NVM reads -
                    // and see whether the handler accepts the next request.
                    {
                        const u8 complete[4] = {0, 0, 0, 0};

                        const bool done = (co_await send_mvm_command(
                                               hcmd_nvm_access, 1,
                                               span<const u8>(complete, sizeof complete)))
                                              .value_or(false);

                        logs::info("nvm complete sent=%d", done ? 1 : 0);
                        astia::log::flush();
                    }
                }
            }

            dump_error_table("after-nvm", init_alive.error_event_table);

            if constexpr (dump_nvm_state) {
                const bool had_access = _link.nic_awake();

                if (!had_access && _link.grab_nic_access()) {
                    u32 counts[4] = {};
                    u32 layout[8] = {};
                    u32 allocator = 0;

                    (void) _link.read_mem(0x457240, counts, 4);
                    (void) _link.read_mem(0x455ca0, layout, 8);
                    (void) _link.read_mem(0x81400c, &allocator, 1);

                    logs::info("nvm post counts=%x %x %x %x alloc=%x",
                               static_cast<unsigned>(counts[0]),
                               static_cast<unsigned>(counts[1]),
                               static_cast<unsigned>(counts[2]),
                               static_cast<unsigned>(counts[3]),
                               static_cast<unsigned>(allocator));
                    logs::info("nvm post layout=%x %x %x %x %x %x %x %x",
                               static_cast<unsigned>(layout[0]),
                               static_cast<unsigned>(layout[1]),
                               static_cast<unsigned>(layout[2]),
                               static_cast<unsigned>(layout[3]),
                               static_cast<unsigned>(layout[4]),
                               static_cast<unsigned>(layout[5]),
                               static_cast<unsigned>(layout[6]),
                               static_cast<unsigned>(layout[7]));

                    const u16 sections[] = {1, 3, 4, 5, 10, 12};

                    for (u16 section : sections) {
                        u32 entry[5] = {};

                        (void) _link.read_mem(0x80df28 + section * 0x14, entry, 5);
                        logs::info("nvm post sec%u type=%x off=%x ptr=%x len=%x fl=%x",
                                   static_cast<unsigned>(section),
                                   static_cast<unsigned>(entry[0] & 0xffff),
                                   static_cast<unsigned>(entry[0] >> 16),
                                   static_cast<unsigned>(entry[1]),
                                   static_cast<unsigned>(entry[2] & 0xffff),
                                   static_cast<unsigned>(entry[3] & 0xffff));
                    }

                    logs::info("nvm post otp 20800=%x 2b800=%x 2b804=%x 2b808=%x",
                               static_cast<unsigned>(_link.read_prph(0xa20800)),
                               static_cast<unsigned>(_link.read_prph(0xa2b800)),
                               static_cast<unsigned>(_link.read_prph(0xa2b804)),
                               static_cast<unsigned>(_link.read_prph(0xa2b808)));

                    if (!had_access)
                        _link.release_nic_access();

                    astia::log::flush();
                }
            }

            // Let any asynchronous uCode work from the NVM reads settle before
            // attributing a later assert to TX_ANT.
            co_await astia::core::delay(500000000ull);

            dump_error_table("pre-ant", init_alive.error_event_table);

            // Variant: the calibration commands crash the init uCode, so skip
            // them entirely and hand off from the plain post-NVM state.
            constexpr bool send_init_calib = true;
            if constexpr (send_init_calib) {
                // Trigger the init image's calibration phase, as iwlmvm does after
                // INIT ALIVE: TX_ANT, then PHY_CONFIGURATION.
                {
                    u8 mvm_command[32];

                    build_tx_ant_cmd(3, mvm_command);

                    // Variant: append 8 zero bytes to the TX_ANT payload.  If the
                    // command FIFO is a shared byte stream, this shifts the
                    // PHY_CFG handler's 12-byte read by 8 bytes - landing it on
                    // our PHY_CFG payload word0 0x330018, which has bits
                    // 16/17/20/21 and would satisfy the antenna-mask check.
                    constexpr bool ant_pad_8 = false;
                    if constexpr (ant_pad_8)
                        for (usz index = tx_ant_cmd_bytes; index < tx_ant_cmd_bytes + 8;
                             ++index) {
                            mvm_command[index] = 0;
                        }

                    const bool ant =
                        ant_before_nvm ||
                        (co_await send_mvm_command(
                             hcmd_tx_ant, 0x1,
                             span<const u8>(mvm_command, ant_pad_8 ? tx_ant_cmd_bytes + 8
                                                                   : tx_ant_cmd_bytes)))
                            .value_or(false);

                    dump_error_table("after-ant", init_alive.error_event_table);

                    // Variant: shift the command stream by 8 bytes with a valid
                    // ECHO command (4-byte header + 4-byte payload) between
                    // TX_ANT and PHY_CFG.  If the stream is shared/byte-oriented,
                    // the PHY_CFG handler's 12-byte read moves from 0x922 to our
                    // payload word0 0x330018, which satisfies the mask check.
                    constexpr bool shift_stream_with_echo = false;
                    if constexpr (shift_stream_with_echo) {
                        for (u32 index = 0; index < 2; ++index) {
                            const bool echoed = (co_await send_mvm_command(
                                                     hcmd_echo, 0x0, span<const u8>()))
                                                    .value_or(false);

                            logs::info("stream shift echo %u=%d",
                                       static_cast<unsigned>(index), echoed ? 1 : 0);
                            astia::log::flush();
                        }
                    }

                    if (calibration.phy_cfg != 0)
                        build_phy_config_from_calibration(calibration, mvm_command);
                    else
                        build_phy_cfg_cmd(0x330018, 0x1b8e00db, 0, mvm_command);

                    logs::info("init phy cfg=%x flow=%x event=%x stash=%d",
                               static_cast<unsigned>(calibration.phy_cfg),
                               static_cast<unsigned>(calibration.calib_flow),
                               static_cast<unsigned>(calibration.calib_event),
                               calibration.phy_cfg != 0 ? 1 : 0);

                    const bool phy = (co_await send_mvm_command(
                                          hcmd_phy_cfg, 0x1,
                                          span<const u8>(mvm_command, phy_cfg_cmd_bytes)))
                                         .value_or(false);

                    dump_error_table("after-phy", init_alive.error_event_table);

                    logs::info("init calib ant=%d phy=%d", ant ? 1 : 0, phy ? 1 : 0);
                    astia::log::flush();
                }

                // Collect the calibration results (CALIB_RES_NOTIF_PHY_DB) until the
                // image reports INIT_COMPLETE.
                {
                    const span<u8> scratch(static_cast<u8*>(_rx_scratch.data()),
                                           _rx_scratch.pages() *
                                               astia::mm::heap::page_bytes);
                    rx_packet      notification;

                    bool init_complete = false;

                    const u64 start = astia::arch::timer_ns();

                    while (!init_complete &&
                           (astia::arch::timer_ns() == 0 ||
                            astia::arch::timer_ns() - start < 8'000'000'000ull)) {
                        while (_rx.next_frame(scratch, notification)) {
                            log_notification(notification);

                            // Keep an owned copy of the PHY DB sections: the
                            // runtime boot after the hand-off needs them.
                            (void) calibration_store.on_notification(
                                notification.cmd, notification.group,
                                span<const u8>(notification.payload,
                                               notification.payload_length));

                            if (notification.cmd == 0x4 && notification.group == 0)
                                init_complete = true;
                        }

                        co_await astia::core::delay(2'000'000ull);
                    }

                    logs::info("init wait complete=%d", init_complete ? 1 : 0);
                    astia::log::flush();
                }
            }

            // The init ALIVE carries the uCode's error event table address; if
            // calibration stalled, its entries say why from the uCode's side.
            dump_error_table("stall", init_alive.error_event_table);

            // FH TX space (iwl-prph.h: used by the notification sender): near
            // zero after the stall would mean the uCode's notifications cannot
            // be delivered.
            if (_link.grab_nic_access()) {
                u32        calib_marker = 0;
                const bool af0_ok       = _link.read_mem(0x812af0, &calib_marker, 1);
                u32        phydb_cfg    = 0;
                const bool cfg_ok       = _link.read_mem(0x80e554, &phydb_cfg, 1);

                {
                    u32        log_words[64]{};
                    const bool log_ok = init_alive.log_event_table != 0;

                    for (u32 scan = 0; log_ok && scan < 0x1000; scan += 0x100) {
                        if (!_link.read_mem(init_alive.log_event_table + scan, log_words,
                                            64))
                            break;

                        for (usz index = 0; index < 64; ++index) {
                            if (log_words[index] != 0)
                                logs::info("log%x=%x",
                                           static_cast<unsigned>(scan + index * 4),
                                           static_cast<unsigned>(log_words[index]));
                        }
                    }
                }

                logs::info("pdwin %x %x %x %x",
                           static_cast<unsigned>(_link.read_prph(0xa35600)),
                           static_cast<unsigned>(_link.read_prph(0xa35604)),
                           static_cast<unsigned>(_link.read_prph(0xa35608)),
                           static_cast<unsigned>(_link.read_prph(0xa3560c)));

                {
                    u32 ipc_words[16]{};

                    if (_link.read_mem(0xd60080, ipc_words, 16)) {
                        for (usz b = 0; b < 16; b += 8) {
                            logs::info("ipc%x=%x %x %x %x %x %x %x %x",
                                       static_cast<unsigned>(0xd60080 + b * 4),
                                       static_cast<unsigned>(ipc_words[b]),
                                       static_cast<unsigned>(ipc_words[b + 1]),
                                       static_cast<unsigned>(ipc_words[b + 2]),
                                       static_cast<unsigned>(ipc_words[b + 3]),
                                       static_cast<unsigned>(ipc_words[b + 4]),
                                       static_cast<unsigned>(ipc_words[b + 5]),
                                       static_cast<unsigned>(ipc_words[b + 6]),
                                       static_cast<unsigned>(ipc_words[b + 7]));
                        }
                    }
                    else {
                        logs::info("ipc read failed");
                    }
                }

                logs::info("stall mon ctl=%x base=%x end=%x wr=%x cyc=%x",
                           static_cast<unsigned>(_link.read_prph(0xa03c00)),
                           static_cast<unsigned>(_link.read_prph(0xa03c1c)),
                           static_cast<unsigned>(_link.read_prph(0xa03c20)),
                           static_cast<unsigned>(_link.read_prph(0xa03c24)),
                           static_cast<unsigned>(_link.read_prph(0xa03c28)));
                logs::info("stall space tx=%x rxsize=%x",
                           static_cast<unsigned>(_link.read_prph(0xa00c34)),
                           static_cast<unsigned>(_link.read_prph(0xa00c88)));

                u32        d680_marker = 0;
                u32        d6f0_marker = 0;
                const bool d680_ok     = _link.read_mem(0x812dc0, &d680_marker, 1);
                const bool d6f0_ok     = _link.read_mem(0x812ad8, &d6f0_marker, 1);

                logs::info("stall d680=%x ok=%d d6f0=%x ok=%d",
                           static_cast<unsigned>(d680_marker), d680_ok ? 1 : 0,
                           static_cast<unsigned>(d6f0_marker), d6f0_ok ? 1 : 0);
                logs::info("stall calib af0=%x ok=%d e554=%x ok=%d a74004=%x",
                           static_cast<unsigned>(calib_marker), af0_ok ? 1 : 0,
                           static_cast<unsigned>(phydb_cfg), cfg_ok ? 1 : 0,
                           static_cast<unsigned>(_link.read_prph(0xa74004)));
                _link.release_nic_access();
                astia::log::flush();
            }

            // Variant: dump the exception context block saved by FUN_26064
            // (r3-r25, gp, sp, blink, ilink1/2, r32-35, r42-45, mlo/mmid/mhi,
            // lp_count, STATUS32).  FUN_e538 stores the original r1 in r15
            // before the save, so the value checked by `and.f 0,r1,0xf00000`
            // is recorded here even though r1 itself is not saved.
            constexpr bool dump_exc_context = false;
            if constexpr (dump_exc_context) {
                if (_link.grab_nic_access()) {
                    astia::u32 words[128]{};

                    for (astia::u32 scan = 0x816000; scan < 0x818000; scan += 0x200) {
                        if (!_link.read_mem(scan, words, 128))
                            continue;

                        for (astia::usz index = 0; index < 128; ++index) {
                            if (words[index] != 0x922)
                                continue;

                            logs::info(
                                "stk%x: %x %x %x %x %x %x %x %x",
                                static_cast<unsigned>(scan + index * 4),
                                static_cast<unsigned>(index >= 4 ? words[index - 4] : 0),
                                static_cast<unsigned>(index >= 3 ? words[index - 3] : 0),
                                static_cast<unsigned>(index >= 2 ? words[index - 2] : 0),
                                static_cast<unsigned>(index >= 1 ? words[index - 1] : 0),
                                static_cast<unsigned>(words[index]),
                                static_cast<unsigned>(index < 124 ? words[index + 1] : 0),
                                static_cast<unsigned>(index < 123 ? words[index + 2] : 0),
                                static_cast<unsigned>(index < 122 ? words[index + 3]
                                                                  : 0));
                        }
                    }

                    if (_link.read_mem(0x80e540, words, 16)) {
                        for (astia::usz base = 0; base < 16; base += 8) {
                            logs::info("nvmglob%x=%x %x %x %x %x %x %x %x",
                                       static_cast<unsigned>(0x80e540 + base * 4),
                                       static_cast<unsigned>(words[base]),
                                       static_cast<unsigned>(words[base + 1]),
                                       static_cast<unsigned>(words[base + 2]),
                                       static_cast<unsigned>(words[base + 3]),
                                       static_cast<unsigned>(words[base + 4]),
                                       static_cast<unsigned>(words[base + 5]),
                                       static_cast<unsigned>(words[base + 6]),
                                       static_cast<unsigned>(words[base + 7]));
                        }
                    }

                    if (_link.read_mem(0x800d40, words, 64)) {
                        for (astia::usz base = 0; base < 64; base += 8) {
                            logs::info("ctx%x=%x %x %x %x %x %x %x %x",
                                       static_cast<unsigned>(0x800d40 + base * 4),
                                       static_cast<unsigned>(words[base]),
                                       static_cast<unsigned>(words[base + 1]),
                                       static_cast<unsigned>(words[base + 2]),
                                       static_cast<unsigned>(words[base + 3]),
                                       static_cast<unsigned>(words[base + 4]),
                                       static_cast<unsigned>(words[base + 5]),
                                       static_cast<unsigned>(words[base + 6]),
                                       static_cast<unsigned>(words[base + 7]));
                        }
                    }

                    _link.release_nic_access();
                    astia::log::flush();
                }
            }

            log_scd_state("init calib");
        }

        // Stage two: iwl_mvm_load_rt_fw stops the device and restarts the
        // hardware before loading the runtime image.  The stop quiesces DMA
        // and the MAC exactly like iwlwifi's iwl_trans_stop_device, and the
        // D3hot-to-D0 cycle performs the device-level reset that re-arms the
        // embedded CPU, which a MAC software reset alone does not.
        constexpr bool run_handoff_stop = false;
        if constexpr (run_handoff_stop) {
            _link.write(csr_int_mask, 0);
            _link.write(csr_int, 0xffffffff);

            if (_link.grab_nic_access()) {
                _link.write_prph(scd_txfact, 0);
                // iwl_scd_deactivate_fifos before stopping TX DMA, as
                // iwl_pcie_tx_stop does.
                _link.write_prph(scd_en_ctrl, 0);
                _link.release_nic_access();
            }

            const bool dma_idle = (co_await _link.stop_fh_dma()).value_or(false);

            _link.clear_bits(csr_gp_cntrl, gp_cntrl_mac_access_req);

            // iwl_pcie_apm_stop's ME handshake: tell the management engine we
            // are leaving before stopping the master.
            _link.set_bits(csr_dbg_link_pwr_mgmt, link_pwr_mgmt_disabled);
            _link.set_bits(csr_hw_if_config,
                           hw_if_config_wake_me | hw_if_config_enable_pme);
            co_await astia::core::delay(1000000ull);
            _link.clear_bits(csr_dbg_link_pwr_mgmt, link_pwr_mgmt_disabled);
            co_await astia::core::delay(5000000ull);

            const bool master = _link.apm_stop_master();

            co_await _link.sw_reset();
            _link.clear_bits(csr_gp_cntrl, gp_cntrl_init_done);
            co_await _link.sw_reset();

            logs::info("handoff stop dma=%d master=%d gp=%x rst=%x", dma_idle ? 1 : 0,
                       master ? 1 : 0, static_cast<unsigned>(_link.read(csr_gp_cntrl)),
                       static_cast<unsigned>(_link.read(csr_reset)));
            astia::log::flush();

            if (!(co_await pm_reset()).value_or(false)) {
                logs::error("handoff power reset failed");
                detach();

                co_return -EIO;
            }
        }

        // iwl_trans_start_hw, then iwl_trans_start_fw (which runs
        // iwl_pcie_nic_init and re-programs both DMA queues).
        // The standalone runtime flow (no init stage) matches the historical
        // working path: the probe already did apm_init and the queue setup,
        // and the runtime image is loaded directly.
        constexpr bool run_handoff_start = run_init_stage;
        if constexpr (run_handoff_start) {
            if (!(co_await _link.prepare_card_hw()).value_or(false)) {
                logs::error("handoff card ownership failed");
                detach();

                co_return -EIO;
            }

            co_await _link.sw_reset();

            const bool hw_apm = (co_await _link.apm_init()).value_or(false);

            const bool fw_ready =
                hw_apm && (co_await _link.prepare_card_hw()).value_or(false);

            _link.write(csr_int, 0xffffffff);
            _link.write(csr_int_mask, 0);
            _link.write(csr_ucode_drv_gp1_clr, ucode_sw_bit_rfkill);

            // iwlwifi calls apm_init once (in start_hw); a second activation of
            // the NIC is not part of either Linux's or BSD's sequence.
            const bool fw_apm = fw_ready;

            logs::info("handoff start hw_apm=%d fw_ready=%d fw_apm=%d gp=%x",
                       hw_apm ? 1 : 0, fw_ready ? 1 : 0, fw_apm ? 1 : 0,
                       static_cast<unsigned>(_link.read(csr_gp_cntrl)));
            astia::log::flush();

            if (!fw_apm || !_rx.init()) {
                logs::error("handoff hardware start failed");
                detach();

                co_return -EIO;
            }

            // iwl_pcie_tx_init re-programs the keep-warm buffer address on every
            // start; the FH reset clears it, and the runtime image expects it.
            _link.write(fh_kw_mem_addr,
                        static_cast<astia::u32>(_keep_warm.physical() >> 4));

            if (!_tx.init()) {
                logs::error("handoff hardware start failed");
                detach();

                co_return -EIO;
            }

            if (!_tx.init_aux()) {
                logs::error("aux tx queue early start failed");
                detach();

                co_return -EIO;
            }

            _link.write(csr_mac_shadow_reg_ctrl,
                        _link.read(csr_mac_shadow_reg_ctrl) | mac_shadow_reg_enable);

            // The stop's D3hot cycle resets the SCD block; re-apply the
            // scheduler configuration exactly like the cold startup does after
            // keep-warm.  Missing this left the runtime unable to fetch.
            if (_link.grab_nic_access()) {
                _link.write_prph(scd_gp_ctrl, _link.read_prph(scd_gp_ctrl) |
                                                  scd_gp_ctrl_auto_active |
                                                  scd_gp_ctrl_enable_31q);
                _link.release_nic_access();
            }
        }

        _link.enable_fw_load();

        if (!(co_await loader.load(parsed.runtime)).value_or(false)) {
            logs::error("runtime firmware upload failed");
            detach();

            co_return -EIO;
        }

        logs::info("runtime firmware uploaded sections=%u",
                   static_cast<unsigned>(parsed.runtime.count));
        astia::log::flush();

        // The runtime uCode raises ALIVE immediately after the final
        // FH_UCODE_LOAD_STATUS write (seen in the ground-truth trace as
        // CSR_INT bit 0 set right after the load completes).  Clearing
        // CSR_INT here would wipe that sticky bit before wait_alive polls
        // it; iwlwifi only clears interrupts before the load, never after.
        if (!(co_await _link.wait_alive()).value_or(false)) {
            logs::error("runtime firmware did not signal ALIVE");

            // The interrupt bit is only a hint: if the runtime CPU ran at all
            // its ALIVE notification sits in the RX ring even when the bit
            // was missed.  Drain and report before giving up.
            {
                const span<u8> scratch(static_cast<u8*>(_rx_scratch.data()),
                                       _rx_scratch.pages() * astia::mm::heap::page_bytes);
                rx_packet      notification;

                while (_rx.next_frame(scratch, notification)) {
                    log_notification(notification);
                }
            }

            log_device_state("runtime timeout");
            log_scd_state("runtime timeout");

            // The runtime error table lives at a fixed address seen in cold
            // boots (0x811a94): an early assert would be recorded there.
            // Re-power the MAC like the init no-alive path does.
            (void) (co_await _link.prepare_card_hw()).value_or(false);
            (void) (co_await _link.apm_init()).value_or(false);
            (void) (co_await _link.prepare_card_hw()).value_or(false);

            dump_error_table("rt-noalive", 0x811a94);
            detach();

            co_return -EIO;
        }

        alive_data runtime_alive;

        const bool runtime_ok = (co_await collect_alive(runtime_alive)).value_or(false) &&
                                runtime_alive.status == alive_status_ok;

        logs::info("runtime alive status=%x lmac=%u.%u error_tbl=%x scd=%x",
                   static_cast<unsigned>(runtime_alive.status),
                   static_cast<unsigned>(runtime_alive.lmac_major),
                   static_cast<unsigned>(runtime_alive.lmac_minor),
                   static_cast<unsigned>(runtime_alive.error_event_table),
                   static_cast<unsigned>(runtime_alive.scd_base));
        astia::log::flush();

        // iwl_trans_fw_alive runs after the ALIVE notification is consumed,
        // not from the interrupt bit: the uCode is still initializing its own
        // scheduler before that, and programming the queue early leaves it
        // unable to fetch past the first TFD.
        if (!_tx.start(runtime_alive.scd_base)) {
            logs::error("command queue start failed");
            detach();

            co_return -EIO;
        }

        _link.write(csr_mac_shadow_reg_ctrl,
                    _link.read(csr_mac_shadow_reg_ctrl) | mac_shadow_reg_enable);

        log_device_state("runtime alive");
        log_scd_state("runtime alive");

        dump_error_table("post-alive", runtime_alive.error_event_table);

        // Variant: measure how many host commands the runtime keeps
        // serving.  Six ECHOs back to back distinguish a global command
        // budget from handler-specific stops (asserts).
        constexpr bool echo_budget_probe = false;

        // Variant: SF_CFG is part of iwlmvm's pre-PHY_DB order (after
        // shared-mem config); the runtime may need it before PHY_DB.
        constexpr bool send_sf_cfg = false;

        if constexpr (send_sf_cfg) {
            const bool sf =
                (co_await send_mvm_command(hcmd_sf_cfg, 0x1, default_sf_cfg()))
                    .value_or(false);

            logs::info("sf cfg sent=%d", sf ? 1 : 0);
            astia::log::flush();
        }

        if constexpr (echo_budget_probe) {
            for (u32 index = 0; index < 6; ++index) {
                const bool replied =
                    (co_await send_mvm_command(hcmd_echo, 0x0, span<const u8>()))
                        .value_or(false);

                logs::info("echo probe %u replied=%d", static_cast<unsigned>(index),
                           replied ? 1 : 0);
                astia::log::flush();
            }

            // Then one PHY_DB command, then more ECHOs: if the ECHOs still
            // reply the queue is alive and only the PHY_DB handler is done.
            {
                u8  phy_db_cmd[phy_db_header_bytes + 2064];
                usz phy_db_length = 0;

                const gt_phy_db::section& section = gt_phy_db::sections[0];

                if (build_phy_db_cmd(section.type,
                                     span<const u8>(section.data, section.size),
                                     phy_db_cmd, sizeof phy_db_cmd, phy_db_length)) {
                    const bool sent =
                        (co_await send_mvm_command(
                             hcmd_phy_db, 0x1, span<const u8>(phy_db_cmd, phy_db_length)))
                            .value_or(false);

                    logs::info("probe phy_db sent=%d", sent ? 1 : 0);
                    astia::log::flush();
                }

                for (u32 index = 0; index < 2; ++index) {
                    const bool replied =
                        (co_await send_mvm_command(hcmd_echo, 0x0, span<const u8>()))
                            .value_or(false);

                    logs::info("post phy_db echo %u replied=%d",
                               static_cast<unsigned>(index), replied ? 1 : 0);
                    astia::log::flush();
                }
            }
        }

        // Write test: can the host modify device memory while the uCode
        // runs?  SRAM tail word and an unused DRAM record word.
        constexpr bool test_mem_write = false;
        if constexpr (test_mem_write) {
            if (_link.grab_nic_access()) {
                const u32 probe = 0xcafe1234;
                u32       back  = 0;
                u32       orig  = 0;

                (void) _link.read_mem(0x457b00, &orig, 1);
                (void) _link.write_mem(0x457b00, &probe, 1);
                (void) _link.read_mem(0x457b00, &back, 1);
                logs::info("sram write orig=%x back=%x", static_cast<unsigned>(orig),
                           static_cast<unsigned>(back));
                (void) _link.write_mem(0x457b00, &orig, 1);

                (void) _link.read_mem(0x811b40, &orig, 1);
                (void) _link.write_mem(0x811b40, &probe, 1);
                (void) _link.read_mem(0x811b40, &back, 1);
                logs::info("dram write orig=%x back=%x", static_cast<unsigned>(orig),
                           static_cast<unsigned>(back));
                (void) _link.write_mem(0x811b40, &orig, 1);

                _link.release_nic_access();
                astia::log::flush();
            }
        }

        // One-shot dump of the SRAM region the runtime image does not
        // overwrite (compare with the GT capture).
        constexpr bool dump_sram_tail = false;
        if constexpr (dump_sram_tail) {
            if (_link.grab_nic_access()) {
                for (u32 address = 0x44c84c; address < 0x457c00; address += 32) {
                    u32 words[8] = {};

                    if (!_link.read_mem(address, words, 8))
                        break;

                    logs::info(
                        "sram %x %x %x %x %x %x %x %x %x", static_cast<unsigned>(address),
                        static_cast<unsigned>(words[0]), static_cast<unsigned>(words[1]),
                        static_cast<unsigned>(words[2]), static_cast<unsigned>(words[3]),
                        static_cast<unsigned>(words[4]), static_cast<unsigned>(words[5]),
                        static_cast<unsigned>(words[6]), static_cast<unsigned>(words[7]));
                }

                _link.release_nic_access();
                astia::log::flush();
            }
        }

        // Paging blocks are sent on demand when the firmware requests a
        // page; sending them proactively makes the runtime uCode assert
        // (error id 0x71) and stops the command queue.
        constexpr bool send_runtime_paging = true;
        if constexpr (send_runtime_paging) {
            if (parsed.paging_size != 0)
                (void) (co_await send_paging(parsed.runtime, parsed.paging_size))
                    .value_or(false);

            dump_error_table("post-paging", runtime_alive.error_event_table);
        }

        // Boot-phase command order captured from iwlwifi: TX_ANT,
        // PHY_CONFIGURATION, MCC.  SHARED_MEM_CFG belongs to the later
        // interface-start phase.
        constexpr bool send_shared_mem = true;
        if constexpr (send_shared_mem)
            (void) (co_await send_mvm_command(hcmd_shared_mem, group_shared_mem,
                                              span<const u8>()))
                .value_or(false);

        constexpr bool manual_startup = true;
        if constexpr (manual_startup) {
            u8 mvm_command[32];

            build_tx_ant_cmd(3, mvm_command);
            (void) (co_await send_mvm_command(
                        hcmd_tx_ant, 0x1, span<const u8>(mvm_command, tx_ant_cmd_bytes)))
                .value_or(false);

            dump_error_table("post-ant", runtime_alive.error_event_table);

            // Variant: replay the PHY DB captured from stock iwlwifi on
            // this card (GT VM) before PHY_CFG, in iwlwifi's order
            // (TX_ANT, PHY DB, PHY_CFG).  The runtime validates PHY state
            // that the init image's calibration normally produces.
            constexpr bool replay_gt_phy_db = false;
            if constexpr (replay_gt_phy_db) {
                u8 phy_db_cmd[phy_db_header_bytes + 2064];

                // Variant: -1 sends every section; otherwise only TXP
                // sections whose `space` field matches are replayed.
                constexpr int txp_space_only = -1;

                for (const gt_phy_db::section& section : gt_phy_db::sections) {
                    usz phy_db_length = 0;

                    if (section.type == 5 && txp_space_only >= 0 && section.size >= 4) {
                        const u32 space = static_cast<u32>(section.data[0]) |
                                          static_cast<u32>(section.data[1]) << 8 |
                                          static_cast<u32>(section.data[2]) << 16 |
                                          static_cast<u32>(section.data[3]) << 24;

                        if (space != static_cast<u32>(txp_space_only))
                            continue;
                    }

                    if (!build_phy_db_cmd(section.type,
                                          span<const u8>(section.data, section.size),
                                          phy_db_cmd, sizeof phy_db_cmd, phy_db_length))
                        continue;

                    const bool replayed =
                        (co_await send_mvm_command(
                             hcmd_phy_db, 0x1, span<const u8>(phy_db_cmd, phy_db_length)))
                            .value_or(false);

                    logs::info("gt phy db type=%u size=%u sent=%d",
                               static_cast<unsigned>(section.type),
                               static_cast<unsigned>(section.size), replayed ? 1 : 0);
                    astia::log::flush();
                }
            }

            // PHY_CONFIGURATION crashes this runtime uCode (an error record,
            // then no further command replies) unless the init image produced
            // the PHY state it validates; it stays off in the standalone
            // runtime.  GT's captured payload is (0x330018, 0x1b8e00db, 0).
            // Replay this boot's own PHY DB.  iwlwifi sends the sections
            // ascending by id while the init image reports them
            // descending, so sort by the first data word within a type.
            constexpr bool replay_live_phy_db = true;
            if constexpr (replay_live_phy_db) {
                static u8 phy_db_cmd[phy_db_header_bytes + 0x1000];

                const mvm_calibration& collected = calibration_store.calibration();

                bool      replayed[phy_db_section_max]{};
                const u16 ordered_types[4] = {1, 2, 4, 5};
                usz       sent_count       = 0;

                for (u16 type : ordered_types) {
                    const bool channel_group = type >= 4;
                    const u32  passes        = channel_group ? 0x40 : 1;

                    for (u32 slot = 0; slot < passes; ++slot) {
                        for (usz index = 0; index < collected.section_count; ++index) {
                            if (replayed[index] || collected.sections[index].type != type)
                                continue;

                            const span<const u8> data = collected.sections[index].data;

                            u32 first = 0;

                            if (channel_group && data.size() >= 4)
                                first = static_cast<u32>(data[0]) |
                                        static_cast<u32>(data[1]) << 8 |
                                        static_cast<u32>(data[2]) << 16 |
                                        static_cast<u32>(data[3]) << 24;

                            if (channel_group && first != slot)
                                continue;

                            replayed[index] = true;

                            usz length = 0;

                            if (!build_phy_db_cmd(type, data, phy_db_cmd,
                                                  sizeof phy_db_cmd, length))
                                continue;

                            if ((co_await send_mvm_command(
                                     hcmd_phy_db, 0x1,
                                     span<const u8>(phy_db_cmd, length)))
                                    .value_or(false))
                                ++sent_count;
                            else
                                logs::error("live phy db type=%u failed",
                                            static_cast<unsigned>(type));

                            astia::log::flush();
                        }
                    }
                }

                logs::info("live phy db sections=%u sent=%u",
                           static_cast<unsigned>(collected.section_count),
                           static_cast<unsigned>(sent_count));
                astia::log::flush();
            }

            constexpr bool send_phy_cfg = true;

            constexpr bool phy_cfg_zero_payload = false;

            if constexpr (send_phy_cfg) {
                if (phy_cfg_zero_payload)
                    build_phy_cfg_cmd(0, 0, 0, mvm_command);
                else if (calibration.phy_cfg != 0)
                    build_phy_config_from_calibration(calibration, mvm_command);
                else
                    build_phy_cfg_cmd(0x330018, 0x088e10db, 0x0b02909b, mvm_command);

                (void) (co_await send_mvm_command(
                            hcmd_phy_cfg, 0x1,
                            span<const u8>(mvm_command, phy_cfg_cmd_bytes)))
                    .value_or(false);

                dump_error_table("post-phy", runtime_alive.error_event_table);

                // Immediately after PHY_CFG: does the FW still serve a
                // command, or has it already stopped?
                {
                    const bool ok = (co_await send_mvm_command(0x3, 0, span<const u8>()))
                                        .value_or(false);

                    logs::info("early echo sent=%d", ok ? 1 : 0);
                    astia::log::flush();
                }

                // Time-resolved SCD/FH snapshot series (triage plan): is
                // the SCD pointer blocked, is FH channel 7 stuck, or is the
                // head TFD invalid?  Each time point takes a full snapshot
                // and then an immediate one-ECHO control.
                log_scd_snapshot("t0 post-phy");

                co_await astia::core::delay(10000000ull);
                log_scd_snapshot("t+1s");
                dump_error_table("t+1s", runtime_alive.error_event_table);

                {
                    const bool served =
                        (co_await send_mvm_command(0x3, 0, span<const u8>()))
                            .value_or(false);

                    logs::info("t+1s echo served=%d", served ? 1 : 0);
                    astia::log::flush();
                }

                co_await astia::core::delay(10000000ull);
                log_scd_snapshot("t+5s");
                dump_error_table("t+5s", runtime_alive.error_event_table);

                {
                    const bool served =
                        (co_await send_mvm_command(0x3, 0, span<const u8>()))
                            .value_or(false);

                    logs::info("t+5s echo served=%d", served ? 1 : 0);
                    astia::log::flush();
                }

                co_await astia::core::delay(10000000ull);
                log_scd_snapshot("t+10s");
                dump_error_table("t+10s", runtime_alive.error_event_table);

                {
                    const bool served =
                        (co_await send_mvm_command(0x3, 0, span<const u8>()))
                            .value_or(false);

                    logs::info("t+10s echo served=%d", served ? 1 : 0);
                    astia::log::flush();
                }

                // 13 s of pure idle, like the old failing pattern, then the
                // exact same ECHO.  Does a long idle wedge the fetch?
                co_await astia::core::delay(10000000ull);
                log_scd_snapshot("t+23s");
                dump_error_table("t+23s", runtime_alive.error_event_table);

                {
                    const bool served =
                        (co_await send_mvm_command(0x3, 0, span<const u8>()))
                            .value_or(false);

                    logs::info("t+23s echo served=%d", served ? 1 : 0);
                    astia::log::flush();
                }
            }

            for (usz index = 0; index < calibration.section_count; ++index) {
                u8  phy_db[160];
                usz phy_db_length = 0;

                if (build_phy_db_cmd(calibration.sections[index].type,
                                     calibration.sections[index].data, phy_db,
                                     sizeof phy_db, phy_db_length))
                    (void) (co_await send_mvm_command(
                                hcmd_phy_db, 0x1, span<const u8>(phy_db, phy_db_length)))
                        .value_or(false);
            }

            // A/B control after the PHY DB burst.
            {
                const bool served =
                    (co_await send_mvm_command(0x3, 0, span<const u8>())).value_or(false);

                logs::info("post-phy-db echo served=%d", served ? 1 : 0);
                log_scd_snapshot("post-phy-db");
            }

            // MCC_UPDATE commands are sent later by the interface
            // sequence (matching Linux: ZZ then world domain, after
            // POWER_TABLE).
        }

        log_scd_state("after mvm");

        // The engine can drive the captured interface sequence once the
        // hardware path is unblocked; it is dormant until then.
        constexpr bool replay_with_engine = true;
        if (replay_with_engine) {
            mvm_init_engine engine(mvm_interface_sequence());

            u8  mvm_command[160];
            usz phy_db_index = 0;

            engine.start();

            // The startup prefix is already done by the manual startup
            // above; replay only what follows it.
            constexpr bool engine_skip_startup = true;

            const auto is_startup_step = [](const mvm_command_desc& step) {
                // Match the group too: SHARED_MEM_CFG and DQA_ENABLE share
                // command id 0x00 (groups 2 and 5).
                return step.cmd == hcmd_tx_ant || step.cmd == hcmd_phy_cfg ||
                       step.cmd == hcmd_paging_block ||
                       (step.cmd == hcmd_shared_mem && step.group == group_shared_mem) ||
                       step.cmd == hcmd_sf_cfg || step.cmd == hcmd_phy_db;
            };

            // Bisect the sequence: stop after this many processed steps.
            constexpr u32 engine_step_limit = 1000;
            u32           stepped           = 0;

            while (const mvm_command_desc* step = engine.next()) {
                usz length = 0;

                if (stepped >= engine_step_limit)
                    break;

                if (engine_skip_startup && is_startup_step(*step)) {
                    engine.skip();

                    continue;
                }

                // A/B: DQA_ENABLE alone wedges queue 0, so skip it and see
                // whether the rest of the sequence keeps the queue scheduled.
                constexpr bool skip_dqa_enable = false;

                if (skip_dqa_enable && step->cmd == hcmd_dqa_enable) {
                    engine.skip();

                    continue;
                }

                if (step->cmd == hcmd_mac_context) {
                    // Replay the exact payloads captured from stock iwlwifi:
                    // two ADD/MODIFY contexts and the final MODIFY with the
                    // EDCA parameters.
                    static usz capture_index = 0;

                    const mac_ctx_capture& capture = mac_ctx_captures[capture_index];

                    if (capture_index + 1 <
                        sizeof mac_ctx_captures / sizeof mac_ctx_captures[0])
                        ++capture_index;

                    for (usz index = 0; index < capture.size; ++index) {
                        mvm_command[index] = capture.data[index];
                    }

                    // Variant: widen the receive filter on the final
                    // MODIFY context so auth responses pass unassociated
                    // (MAC_FILTER_IN_CONTROL_AND_MGMT on top of 0x44).
                    constexpr bool widen_rx_filter = true;

                    if (widen_rx_filter && capture_index == 2 && capture.size > 0x37)
                        mvm_command[0x34] = 0x46;

                    length = capture.size;

                    logs::info("mvm mac ctx cap=%u action=%x filter=%x",
                               static_cast<unsigned>(capture_index),
                               static_cast<unsigned>(mvm_command[4]),
                               static_cast<unsigned>(mvm_command[0x34]));
                    astia::log::flush();
                }
                else if (step->cmd == hcmd_paging_block && step->group == 0x1) {
                    const bool paged =
                        (co_await send_paging(parsed.runtime, parsed.paging_size))
                            .value_or(false);

                    logs::info("mvm step paging sent=%d", paged ? 1 : 0);
                    astia::log::flush();
                    (void) engine.on_notification(step->cmd, step->group);

                    continue;
                }

                if (length == 0 &&
                    !mvm_step_payload(*step, mvm_command, sizeof mvm_command, length,
                                      &calibration, &phy_db_index)) {
                    logs::info("mvm step %s (%x.%x) needs dynamic payload", step->name,
                               static_cast<unsigned>(step->group),
                               static_cast<unsigned>(step->cmd));
                    engine.skip();

                    continue;
                }

                logs::info("mvm step %s cmd=%x group=%x len=%u", step->name,
                           static_cast<unsigned>(step->cmd),
                           static_cast<unsigned>(step->group),
                           static_cast<unsigned>(length));
                astia::log::flush();

                if (!(co_await send_mvm_command(step->cmd, step->group,
                                                span<const u8>(mvm_command, length)))
                         .value_or(false)) {
                    engine.on_timeout();

                    break;
                }

                (void) engine.on_notification(step->cmd, step->group);
                ++stepped;
            }

            logs::info("mvm engine state=%u completed=%u",
                       static_cast<unsigned>(engine.state()),
                       static_cast<unsigned>(engine.completed()));
            astia::log::flush();

            dump_error_table("post-engine", runtime_alive.error_event_table);
        }

        // PHY context probe: tune the PHY to a channel so beacons can be
        // received (the foundation for a driver-side scan).
        constexpr bool phy_context_probe = true;
        if constexpr (phy_context_probe) {
            u8 payload[36]{};

            const u32 channel = 6;

            // struct iwl_phy_context_cmd_v1: id_and_color, action,
            // apply_time, tx_param_color, channel_info v1 {band, channel,
            // width, ctrl_pos}, tail {txchain_info, rxchain_info,
            // acquisition_data, dsp_cfg_flags}.  The runtime's action
            // values are 1 = ADD, 2 = MODIFY, 3 = REMOVE.
            payload[4]    = 1; // FW_CTXT_ACTION_ADD
            payload[0x10] = 1; // PHY_BAND_24
            payload[0x11] = static_cast<u8>(channel);
            payload[0x12] = 0; // IWL_PHY_CHANNEL_MODE20
            payload[0x13] = 0; // ctrl pos

            const u32 txchain = 3;
            const u32 rxchain = (3u << 1) | (1u << 10) | (1u << 12);

            payload[0x14] = static_cast<u8>(txchain);
            payload[0x18] = static_cast<u8>(rxchain);
            payload[0x19] = static_cast<u8>(rxchain >> 8);

            const bool sent = (co_await send_mvm_command(
                                   0x08, 0x1, span<const u8>(payload, sizeof payload)))
                                  .value_or(false);

            logs::info("phy context sent=%d", sent ? 1 : 0);
            astia::log::flush();

            dump_error_table("post-phyctx", 0x811a94);

            // Read back the stored PHY table entry: the channel the
            // firmware actually recorded.
            if (_link.grab_nic_access()) {
                u32 words[12]{};

                (void) _link.read_mem(0x44dce0, words, 12);
                logs::info(
                    "phy table %x %x %x %x %x %x %x %x", static_cast<unsigned>(words[0]),
                    static_cast<unsigned>(words[1]), static_cast<unsigned>(words[2]),
                    static_cast<unsigned>(words[3]), static_cast<unsigned>(words[4]),
                    static_cast<unsigned>(words[5]), static_cast<unsigned>(words[6]),
                    static_cast<unsigned>(words[7]));

                u32 ids[8]{};

                (void) _link.read_mem(0x44dd18, ids, 8);
                logs::info("phy ids %x %x %x %x %x %x %x %x",
                           static_cast<unsigned>(ids[0]), static_cast<unsigned>(ids[1]),
                           static_cast<unsigned>(ids[2]), static_cast<unsigned>(ids[3]),
                           static_cast<unsigned>(ids[4]), static_cast<unsigned>(ids[5]),
                           static_cast<unsigned>(ids[6]), static_cast<unsigned>(ids[7]));
                _link.release_nic_access();
                astia::log::flush();
            }

            const span<u8> scratch(static_cast<u8*>(_rx_scratch.data()),
                                   _rx_scratch.pages() * astia::mm::heap::page_bytes);
            rx_packet      notification;

            // Bind the MAC and PHY contexts on this LMAC: without a
            // binding the receiver has no context to run.
            constexpr bool binding_probe = true;

            if constexpr (binding_probe) {
                // struct iwl_binding_cmd_v1 (iwlwifi sends V1 unless the
                // firmware has IWL_UCODE_TLV_CAPA_BINDING_CDB_SUPPORT,
                // which the 8265 does not): id_and_color, action, macs[3],
                // phy.  Action 1 = ADD in this firmware.
                u8 binding[24]{};

                binding[4] = 1;

                for (usz index = 12; index < 20; ++index) {
                    binding[index] = 0xff;
                } // macs[1], macs[2] unused

                const bool bound =
                    (co_await send_mvm_command(0x2b, 0x1,
                                               span<const u8>(binding, sizeof binding)))
                        .value_or(false);

                logs::info("binding sent=%d", bound ? 1 : 0);
                astia::log::flush();

                co_await astia::core::delay(50000000ull);
                dump_error_table("post-binding", 0x811a94);
            }

            const u64 drain_start = astia::arch::timer_ns();

            while (astia::arch::timer_ns() == 0 ||
                   astia::arch::timer_ns() - drain_start < 5'000'000'000ull) {
                while (_rx.next_frame(scratch, notification)) {
                    log_notification(notification);
                }

                co_await astia::core::delay(2'000'000ull);
            }

            logs::info("phy context drain done");
            astia::log::flush();
        }

        // Attach the radio to the driver before scan or publication.
        _radio.attach(*this);

        // Scan probe: run a scan through the radio API and log the parsed
        // BSS table.
        constexpr bool scan_probe = false;
        if constexpr (scan_probe) {
            const bool scanned = _radio.scan();

            astia::wifi::bss_info table[astia::wifi::bss_max];

            const usz count = _radio.scan_results(table, astia::wifi::bss_max);

            logs::info("scan probe ok=%d count=%u", scanned ? 1 : 0,
                       static_cast<unsigned>(count));

            for (usz index = 0; index < count; ++index) {
                const astia::wifi::bss_info& bss = table[index];

                char text[astia::wifi::ssid_max + 1]{};

                for (usz byte = 0; byte < bss.ssid_length && byte < astia::wifi::ssid_max;
                     ++byte) {
                    text[byte] = static_cast<char>(bss.ssid[byte]);
                }

                logs::info(
                    "bss %u %x:%x:%x:%x:%x:%x ch=%u sig=%d sec=%u ssid=%s",
                    static_cast<unsigned>(index), static_cast<unsigned>(bss.bssid[0]),
                    static_cast<unsigned>(bss.bssid[1]),
                    static_cast<unsigned>(bss.bssid[2]),
                    static_cast<unsigned>(bss.bssid[3]),
                    static_cast<unsigned>(bss.bssid[4]),
                    static_cast<unsigned>(bss.bssid[5]),
                    static_cast<unsigned>(bss.channel), static_cast<int>(bss.signal),
                    static_cast<unsigned>(bss.cipher), static_cast<const char*>(text));
            }

            astia::log::flush();
        }

        if (_link.grab_nic_access()) {
            const astia::u32 mac0 = _link.read_prph(prph_wfmp_mac_addr_0);
            const astia::u32 mac1 = _link.read_prph(prph_wfmp_mac_addr_1);

            _link.release_nic_access();

            const astia::u8* a = reinterpret_cast<const astia::u8*>(&mac0);
            const astia::u8* b = reinterpret_cast<const astia::u8*>(&mac1);

            _mac[0] = a[3];
            _mac[1] = a[2];
            _mac[2] = a[1];
            _mac[3] = a[0];
            _mac[4] = b[1];
            _mac[5] = b[0];

            logs::info("mac %x:%x:%x:%x:%x:%x", static_cast<unsigned>(_mac[0]),
                       static_cast<unsigned>(_mac[1]), static_cast<unsigned>(_mac[2]),
                       static_cast<unsigned>(_mac[3]), static_cast<unsigned>(_mac[4]),
                       static_cast<unsigned>(_mac[5]));
            astia::log::flush();
        }

        if (runtime_alive.error_event_table != 0 && _link.grab_nic_access()) {
            astia::u32 words[16]{};

            if (_link.read_mem(runtime_alive.error_event_table, words, 16)) {
                for (astia::usz index = 0; index < 16; ++index) {
                    logs::info("err[%u]=%x", static_cast<unsigned>(index),
                               static_cast<unsigned>(words[index]));
                }
            }

            _link.release_nic_access();
            astia::log::flush();
        }

        // Clear interrupt latches left from the INIT ALIVE before probing
        // the command path, so the status after a send is meaningful.
        _link.write(csr_fh_int_status, _link.read(csr_fh_int_status));
        _link.write(csr_int, 0xffffffff);

        _rx.reset_events();

        // Diagnostic only - and a second NVM request stalls the command
        // queue (the firmware serves one NVM request per boot).
        constexpr bool dump_nvm_section_10 = false;
        if constexpr (dump_nvm_section_10) {
            const astia::u16 sections[] = {10};
            const astia::u8  mac[]      = {0xf8, 0x34, 0x41, 0x26, 0x4a, 0x58};

            for (astia::u16 section : sections) {
                const span<u8> section_data(static_cast<u8*>(_nvm_data.data()),
                                            _nvm_data.pages() *
                                                astia::mm::heap::page_bytes);
                astia::u32     total = 0;

                if (!(co_await read_nvm_section(section, section_data, total))
                         .value_or(false)) {
                    logs::info("nvm %u read failed", static_cast<unsigned>(section));
                    astia::log::flush();

                    continue;
                }

                logs::info("nvm %u total=%u head=%x %x %x %x %x %x %x %x %x %x %x %x %x "
                           "%x %x %x",
                           static_cast<unsigned>(section), static_cast<unsigned>(total),
                           static_cast<unsigned>(section_data[0]),
                           static_cast<unsigned>(section_data[1]),
                           static_cast<unsigned>(section_data[2]),
                           static_cast<unsigned>(section_data[3]),
                           static_cast<unsigned>(section_data[4]),
                           static_cast<unsigned>(section_data[5]),
                           static_cast<unsigned>(section_data[6]),
                           static_cast<unsigned>(section_data[7]),
                           static_cast<unsigned>(section_data[8]),
                           static_cast<unsigned>(section_data[9]),
                           static_cast<unsigned>(section_data[10]),
                           static_cast<unsigned>(section_data[11]),
                           static_cast<unsigned>(section_data[12]),
                           static_cast<unsigned>(section_data[13]),
                           static_cast<unsigned>(section_data[14]),
                           static_cast<unsigned>(section_data[15]));

                bool found = false;

                for (astia::usz index = 0; index + sizeof mac <= total && !found;
                     ++index) {
                    bool equal = true;

                    for (astia::usz byte = 0; byte < sizeof mac; ++byte) {
                        if (section_data[index + byte] != mac[byte])
                            equal = false;
                    }

                    found = equal;
                }

                logs::info("nvm %u mac found=%d", static_cast<unsigned>(section),
                           found ? 1 : 0);
                astia::log::flush();
            }
        }

        for (astia::usz index = 0; index < 6; ++index) {
            logs::info("buf%u=%x", static_cast<unsigned>(index),
                       static_cast<unsigned>(_rx.buffer_word(index)));
        }

        astia::log::flush();

        for (astia::usz index = 0; index < _rx.event_count(); ++index) {
            const rx_event& event = _rx.events()[index];

            logs::info(
                "rxev kind=%u read=%u closed=%u len=%u need=%u",
                static_cast<unsigned>(event.kind), static_cast<unsigned>(event.read),
                static_cast<unsigned>(event.closed), static_cast<unsigned>(event.length),
                static_cast<unsigned>(event.needed));
        }

        astia::log::flush();

        {
            const span<u8> scratch(static_cast<u8*>(_rx_scratch.data()),
                                   _rx_scratch.pages() * astia::mm::heap::page_bytes);
            rx_packet      extra;

            while (_rx.next_frame(scratch, extra)) {
                logs::info("pkt cmd=%x group=%x len=%u", static_cast<unsigned>(extra.cmd),
                           static_cast<unsigned>(extra.group),
                           static_cast<unsigned>(extra.length));

                for (astia::usz index = 0; index < extra.payload_length && index < 12;
                     ++index) {
                    logs::info("  d[%u]=%x", static_cast<unsigned>(index),
                               static_cast<unsigned>(extra.payload[index]));
                }
            }

            astia::log::flush();
        }

        if (false) {
            logs::info("scd_base before=%x after=%x",
                       static_cast<unsigned>(_tx.scd_base_before()),
                       static_cast<unsigned>(_tx.scd_base()));

            if (_link.grab_nic_access()) {
                astia::u32 context[2]{};

                (void) _link.read_mem(_tx.scd_base() + scd_context_queue_offset(0),
                                      context, 2);
                logs::info("scd rdptr=%x wrptr=%x",
                           static_cast<unsigned>(_link.read_prph(scd_queue_rdptr(0))),
                           static_cast<unsigned>(_link.read_prph(scd_queue_wrptr(0))));
                logs::info("scd en=%x active=%x ctx=%x %x cbbc=%x",
                           static_cast<unsigned>(_link.read_prph(scd_en_ctrl)),
                           static_cast<unsigned>(_link.read_prph(scd_active)),
                           static_cast<unsigned>(context[0]),
                           static_cast<unsigned>(context[1]),
                           static_cast<unsigned>(_link.read(fh_mem_cbbc_queue(0))));
                _link.release_nic_access();
            }

            logs::info("nvm sw read failed wrptr=%x fh=%x int=%x tssr=%x fh_err=%x",
                       static_cast<unsigned>(_link.read(hbus_targ_wrptr)),
                       static_cast<unsigned>(_link.read(csr_fh_int_status)),
                       static_cast<unsigned>(_link.read(csr_int)),
                       static_cast<unsigned>(_link.read(fh_tssr_tx_status_reg)),
                       static_cast<unsigned>(_link.read(fh_tssr_tx_error_reg)));

            if (_link.grab_nic_access()) {
                logs::info("scd queue status=%x", static_cast<unsigned>(_link.read_prph(
                                                      scd_queue_status_bits(0))));
                _link.release_nic_access();
            }
        }

        astia::log::flush();

        // A/B control right after the engine replay.
        {
            const bool served =
                (co_await send_mvm_command(0x3, 0, span<const u8>())).value_or(false);

            logs::info("post-engine echo served=%d", served ? 1 : 0);
            log_scd_snapshot("post-engine");
        }

        // Let the command queue drain first: the runtime processes
        // commands in order and the echo is the final liveness check.
        {
            const u64 drain_start = astia::arch::timer_ns();

            for (astia::u32 attempt = 0; attempt < 400; ++attempt) {
                if (_link.grab_nic_access()) {
                    const astia::u32 rd = _link.read_prph(scd_queue_rdptr(0));
                    const astia::u32 wr = _link.read_prph(scd_queue_wrptr(0));

                    _link.release_nic_access();

                    if ((rd & 0xff) == (wr & 0xff))
                        break;
                }

                if (astia::arch::timer_ns() != 0 &&
                    astia::arch::timer_ns() - drain_start >= 2'000'000'000ull)
                    break;

                co_await astia::core::delay(5'000'000ull);
            }
        }

        u32 pre_rd = 0;
        u32 pre_wr = 0;

        if (_link.grab_nic_access()) {
            pre_rd = _link.read_prph(scd_queue_rdptr(0));
            pre_wr = _link.read_prph(scd_queue_wrptr(0));

            _link.release_nic_access();
        }

        if (_tx.send(0x3, 0, span<const u8>())) {
            const span<u8> scratch(static_cast<u8*>(_rx_scratch.data()),
                                   _rx_scratch.pages() * astia::mm::heap::page_bytes);
            rx_packet      response;

            bool replied = false;

            const u64 echo_start = astia::arch::timer_ns();

            for (astia::u32 attempt = 0; attempt < 20000 && !replied; ++attempt) {
                if (!_rx.next_frame(scratch, response)) {
                    if (astia::arch::timer_ns() != 0 &&
                        astia::arch::timer_ns() - echo_start >= 2'000'000'000ull)
                        break;

                    co_await astia::core::delay(100'000ull);

                    continue;
                }

                logs::info("echo rx cmd=%x group=%x len=%u",
                           static_cast<unsigned>(response.cmd),
                           static_cast<unsigned>(response.group),
                           static_cast<unsigned>(response.length));

                if (response.cmd == 0x3) {
                    replied = true;

                    logs::info("echo reply len=%u first=%x",
                               static_cast<unsigned>(response.length),
                               static_cast<unsigned>(response.payload[0]));
                }
            }

            logs::info("echo replied=%d", replied ? 1 : 0);

            if (_link.grab_nic_access()) {
                logs::info(
                    "echo scd sts=%x rd=%x wr=%x gp=%x",
                    static_cast<unsigned>(_link.read_prph(scd_queue_status_bits(0))),
                    static_cast<unsigned>(_link.read_prph(scd_queue_rdptr(0))),
                    static_cast<unsigned>(_link.read_prph(scd_queue_wrptr(0))),
                    static_cast<unsigned>(_link.read(csr_gp_cntrl)));

                {
                    const astia::u32 tssr = _link.read(fh_tssr_tx_status_reg);

                    logs::info("echo fh tssr=%x ch7_idle=%d", static_cast<unsigned>(tssr),
                               (tssr & fh_tssr_tx_status_msk_chnl_idle(7)) ? 1 : 0);
                }

                logs::info("echo pre rd=%x wr=%x", static_cast<unsigned>(pre_rd),
                           static_cast<unsigned>(pre_wr));
                _tx.dump_slot(pre_rd & 0xff);
                _tx.dump_slot((pre_rd + 1) & 0xff);

                // A/B step (a): with everything else unchanged, reassert the
                // queue ACTIVE bit and TXFACT, then ring once.  If the SCD
                // moves, the fetch was gated; if not, the uCode scheduler or
                // a handler is holding the queue.
                _link.write_prph(scd_active, 1);
                _link.write_prph(scd_txfact, 0xff);
                astia::log::flush();
                _link.release_nic_access();

                _tx.ring();
                co_await astia::core::delay(100000000ull);

                if (_link.grab_nic_access()) {
                    logs::info("after reassert rd=%x wr=%x act=%x txfact=%x",
                               static_cast<unsigned>(_link.read_prph(scd_queue_rdptr(0))),
                               static_cast<unsigned>(_link.read_prph(scd_queue_wrptr(0))),
                               static_cast<unsigned>(_link.read_prph(scd_active)),
                               static_cast<unsigned>(_link.read_prph(scd_txfact)));
                    _link.release_nic_access();
                }

                astia::log::flush();
            }

            astia::log::flush();
        }

        if (!runtime_ok) {
            logs::error("runtime ALIVE notification invalid");
            detach();

            co_return -EIO;
        }

        if (!astia::wifi::register_device(_radio)) {
            detach();

            co_return -ENODEV;
        }

        logs::info("radio published");
        astia::log::flush();

        _published = &_radio;

        _netdev.set_kind(astia::net::link_kind::ethernet);
        _netdev.set_mac(_mac);
        _netdev.set_mtu(1500);
        _netdev.clear_link_flags(astia::net::link_up);
        _netdev.tx().set_kick(&driver::kick_tx, this);

        if (!network_devices().register_device(_netdev)) {
            logs::error("netdev registration failed");
            astia::log::flush();
        }
        else {
            _netdev_registered = true;

            const auto bound = co_await astia::net::bus::bind(_netdev);

            const bool bound_ok = bound.has_value && bound.value;

            logs::info("netdev wln0 registered bound=%d", bound_ok ? 1 : 0);
            astia::log::flush();
        }

        co_return 0;
    }

    astia::core::task<astia::i64> driver::start(const astia::hw::device_info&) {
        co_return 0;
    }

    astia::core::task<void> driver::stop(const astia::hw::device_info&) {
        co_return astia::error_t::enone;
    }

    astia::core::task<void> driver::remove(const astia::hw::device_info&) {
        stop_data_poll();

        if (_netdev_registered) {
            (void) co_await astia::net::bus::unbind(_netdev);
            network_devices().unregister_device(_netdev);

            _netdev_registered = false;
        }

        detach();

        co_return astia::error_t::enone;
    }

    astia::core::task<bool> driver::collect_alive(alive_data& out) {
        rx_packet      packet;
        const span<u8> scratch(static_cast<u8*>(_rx_scratch.data()),
                               _rx_scratch.pages() * astia::mm::heap::page_bytes);

        const u64 alive_start = astia::arch::timer_ns();

        for (u32 attempt = 0; attempt < 2000; ++attempt) {
            if (!_rx.next_frame(scratch, packet)) {
                if (astia::arch::timer_ns() != 0 &&
                    astia::arch::timer_ns() - alive_start >= 200'000'000ull)
                    break;

                co_await astia::core::delay(100'000ull);

                continue;
            }

            const bool is_alive = packet.cmd == 1 && packet.group == 0;
            const bool parsed =
                is_alive &&
                parse_alive(span<const u8>(packet.payload, packet.payload_length), out);

            logs::info("rx cmd=%x group=%x len=%u", static_cast<unsigned>(packet.cmd),
                       static_cast<unsigned>(packet.group),
                       static_cast<unsigned>(packet.length));
            astia::log::flush();

            if (parsed)
                co_return true;
        }

        co_return false;
    }

    void driver::log_notification(const rx_packet& packet) {
        u32 data[4]{};

        for (usz index = 0; index < 4 && (index + 1) * 4 <= packet.payload_length;
             ++index) {
            const u8* bytes = packet.payload + index * 4;

            data[index] = static_cast<u32>(bytes[0]) | (static_cast<u32>(bytes[1]) << 8) |
                          (static_cast<u32>(bytes[2]) << 16) |
                          (static_cast<u32>(bytes[3]) << 24);
        }

        logs::info("init notif cmd=%x group=%x len=%u data=%x %x %x %x",
                   static_cast<unsigned>(packet.cmd), static_cast<unsigned>(packet.group),
                   static_cast<unsigned>(packet.length), static_cast<unsigned>(data[0]),
                   static_cast<unsigned>(data[1]), static_cast<unsigned>(data[2]),
                   static_cast<unsigned>(data[3]));
    }

    void driver::log_device_state(const char* tag) {
        logs::info("%s gp=%x hw_if=%x tssr=%x txerr=%x gp1=%x gp2m=%x", tag,
                   static_cast<unsigned>(_link.read(csr_gp_cntrl)),
                   static_cast<unsigned>(_link.read(csr_hw_if_config)),
                   static_cast<unsigned>(_link.read(fh_tssr_tx_status_reg)),
                   static_cast<unsigned>(_link.read(fh_tssr_tx_error_reg)),
                   static_cast<unsigned>(_link.read(csr_ucode_drv_gp1)),
                   static_cast<unsigned>(_link.read(csr_ucode_drv_gp2)));

        if (_link.grab_nic_access()) {
            logs::info(
                "%s cpu1=%x cpu2=%x arc1=%x lmac1=%x lmac2=%x hpm=%x release=%x gp2=%x",
                tag, static_cast<unsigned>(_link.read_prph(prph_sb_cpu1_status)),
                static_cast<unsigned>(_link.read_prph(prph_sb_cpu2_status)),
                static_cast<unsigned>(_link.read_prph(prph_arc1_pd_status)),
                static_cast<unsigned>(_link.read_prph(prph_lmac1_pd_status)),
                static_cast<unsigned>(_link.read_prph(prph_lmac2_pd_status)),
                static_cast<unsigned>(_link.read_prph(prph_secondary_state)),
                static_cast<unsigned>(_link.read_prph(prph_release_cpu_reset)),
                static_cast<unsigned>(_link.read_prph(prph_wfpm_gp2)));
            logs::info("%s apmg ctrl=%x en=%x dis=%x stt=%x", tag,
                       static_cast<unsigned>(_link.read_prph(prph_apmg_clk_ctrl)),
                       static_cast<unsigned>(_link.read_prph(prph_apmg_clk_en)),
                       static_cast<unsigned>(_link.read_prph(prph_apmg_clk_dis)),
                       static_cast<unsigned>(_link.read_prph(prph_apmg_pcidev_stt)));
            _link.release_nic_access();
        }

        astia::log::flush();
    }

    u8 driver::capability_offset(u8 id) const {
        for (usz index = 0; index < _pci->capability_count; ++index) {
            const astia::hw::pci_capability& capability = _pci->capabilities[index];

            if (capability.id == id)
                return capability.offset;
        }

        return 0;
    }

    astia::core::task<bool> driver::flr_reset() {
        const u8 pcie_offset = capability_offset(0x10);
        if (pcie_offset == 0)
            co_return false;

        u16 device_control = 0;

        if (!astia::hw::pci_config_read16(_pci->bdf, pcie_offset + 0x08, device_control))
            co_return false;

        // A DCCM signature tells whether the reset was really delivered:
        // if the previous image's data survives, the FLR was virtual.
        // Enable MAC access so the DCCM signature can be read.
        (void) (co_await _link.prepare_card_hw()).value_or(false);
        (void) (co_await _link.apm_init()).value_or(false);

        u32  before_sig[4]{};
        bool before_ok = false;

        if (_link.grab_nic_access()) {
            before_ok = _link.read_mem(0x800000, before_sig, 4);

            _link.release_nic_access();
        }

        // Save the standard PCI header (command, BARs, ...) before the
        // reset.  FLR returns the function to its reset config state, so
        // memory decoding and the BARs must be restored before any register
        // access to the device window.
        u32  saved_config[16]{};
        bool config_saved = true;

        for (usz index = 0; index < 16; ++index) {
            if (!astia::hw::pci_config_read32(_pci->bdf, static_cast<u16>(index * 4),
                                              saved_config[index])) {
                config_saved = false;

                break;
            }
        }

        // Set the initiate bit (15); the platform completes the reset and
        // clears it.  The spec requires at least 100 ms with no access.
        if (!astia::hw::pci_config_write16(_pci->bdf, pcie_offset + 0x08,
                                           device_control | 0x8000))
            co_return false;

        co_await astia::core::delay(200000000ull);

        if (config_saved) {
            // Restore BARs and other header fields while memory decoding is
            // still off, then restore command/status last so memory decode and
            // bus mastering come back on.
            for (usz index = 2; index < 16; ++index) {
                (void) astia::hw::pci_config_write32(
                    _pci->bdf, static_cast<u16>(index * 4), saved_config[index]);
            }

            (void) astia::hw::pci_config_write32(_pci->bdf, 0x04, saved_config[1]);

            u16 restored_command = 0;

            (void) astia::hw::pci_config_read16(_pci->bdf, 0x04, restored_command);

            _pci->command            = restored_command;
            _pci->memory_enabled     = (restored_command & 0x0002) != 0;
            _pci->bus_master_enabled = (restored_command & 0x0004) != 0;

            logs::info("flr config restored command=%x bar0=%x/%x",
                       static_cast<unsigned>(restored_command),
                       static_cast<unsigned>(saved_config[4]),
                       static_cast<unsigned>(saved_config[5]));
            astia::log::flush();
        }
        else {
            logs::error("flr config save failed");
            astia::log::flush();
        }

        (void) (co_await _link.prepare_card_hw()).value_or(false);
        (void) (co_await _link.apm_init()).value_or(false);

        u32  after_sig[4]{};
        bool after_ok = false;

        if (_link.grab_nic_access()) {
            after_ok = _link.read_mem(0x800000, after_sig, 4);

            _link.release_nic_access();
        }

        logs::info("flr signature before=%x %x %x %x ok=%d",
                   static_cast<unsigned>(before_sig[0]),
                   static_cast<unsigned>(before_sig[1]),
                   static_cast<unsigned>(before_sig[2]),
                   static_cast<unsigned>(before_sig[3]), before_ok ? 1 : 0);
        logs::info(
            "flr signature after=%x %x %x %x ok=%d", static_cast<unsigned>(after_sig[0]),
            static_cast<unsigned>(after_sig[1]), static_cast<unsigned>(after_sig[2]),
            static_cast<unsigned>(after_sig[3]), after_ok ? 1 : 0);
        astia::log::flush();

        u16 after = 0;

        (void) astia::hw::pci_config_read16(_pci->bdf, pcie_offset + 0x08, after);

        logs::info("flr reset ctl=%x complete=%d", static_cast<unsigned>(after),
                   (after & 0x8000) == 0 ? 1 : 0);
        astia::log::flush();

        co_return (after & 0x8000) == 0;
    }

    astia::core::task<bool> driver::pm_reset() {
        const u8 pm_offset = capability_offset(0x01);
        if (pm_offset == 0)
            co_return false;

        u16 command = 0;

        if (!astia::hw::pci_config_read16(_pci->bdf, 0x04, command))
            co_return false;

        // Enter D3hot with PME disabled and co_return to D0: the reset Linux
        // performs in pci_pm_reset, and a device-level reset that re-arms
        // the embedded CPU where a MAC software reset does not.
        if (!astia::hw::pci_config_write16(_pci->bdf, pm_offset + 0x04, 0x0003))
            co_return false;

        co_await astia::core::delay(20000000ull);

        u16 armed = 0;

        (void) astia::hw::pci_config_read16(_pci->bdf, pm_offset + 0x04, armed);

        if (!astia::hw::pci_config_write16(_pci->bdf, pm_offset + 0x04, 0x0000))
            co_return false;

        co_await astia::core::delay(20000000ull);

        // D3hot may drop the memory-space and bus-master enables.
        (void) astia::hw::pci_config_write16(_pci->bdf, 0x04, command);

        u16 pmcsr = 0;

        (void) astia::hw::pci_config_read16(_pci->bdf, pm_offset + 0x04, pmcsr);

        logs::info("pm reset d3=%x pmcsr=%x command=%x", static_cast<unsigned>(armed),
                   static_cast<unsigned>(pmcsr), static_cast<unsigned>(command));
        astia::log::flush();

        co_return (pmcsr & 0x3) == 0;
    }

    void driver::log_power_state(const char* tag) {
        const u8 pcie_offset = capability_offset(0x10);
        const u8 pm_offset   = capability_offset(0x01);

        u16 device_control      = 0;
        u16 device_control2     = 0;
        u16 link_control        = 0;
        u16 link_status         = 0;
        u16 pmcsr               = 0;
        u32 device_capabilities = 0;

        if (pcie_offset != 0) {
            (void) astia::hw::pci_config_read32(_pci->bdf, pcie_offset + 0x04,
                                                device_capabilities);
            (void) astia::hw::pci_config_read16(_pci->bdf, pcie_offset + 0x08,
                                                device_control);
            (void) astia::hw::pci_config_read16(_pci->bdf, pcie_offset + 0x10,
                                                link_control);
            (void) astia::hw::pci_config_read16(_pci->bdf, pcie_offset + 0x12,
                                                link_status);
            (void) astia::hw::pci_config_read16(_pci->bdf, pcie_offset + 0x28,
                                                device_control2);
        }

        if (pm_offset != 0)
            (void) astia::hw::pci_config_read16(_pci->bdf, pm_offset + 0x04, pmcsr);

        logs::info(
            "%s pci link_ctl=%x link_sts=%x dev_ctl=%x dev_ctl2=%x pmcsr=%x "
            "dev_cap=%x flr=%d",
            tag, static_cast<unsigned>(link_control), static_cast<unsigned>(link_status),
            static_cast<unsigned>(device_control), static_cast<unsigned>(device_control2),
            static_cast<unsigned>(pmcsr), static_cast<unsigned>(device_capabilities),
            static_cast<unsigned>((device_capabilities >> 28) & 1));
        astia::log::flush();
    }

    void driver::dump_error_table(const char* tag, u32 address) {
        if (address == 0 || !_link.grab_nic_access())
            return;

        astia::u32 words[32]{};

        if (_link.read_mem(address, words, 32)) {
            for (astia::usz base = 0; base < 32; base += 8) {
                logs::info("%s err%u=%x %x %x %x %x %x %x %x", tag,
                           static_cast<unsigned>(base),
                           static_cast<unsigned>(words[base]),
                           static_cast<unsigned>(words[base + 1]),
                           static_cast<unsigned>(words[base + 2]),
                           static_cast<unsigned>(words[base + 3]),
                           static_cast<unsigned>(words[base + 4]),
                           static_cast<unsigned>(words[base + 5]),
                           static_cast<unsigned>(words[base + 6]),
                           static_cast<unsigned>(words[base + 7]));
            }
        }

        _link.release_nic_access();
        astia::log::flush();
    }

    void driver::log_scd_state(const char* tag) {
        if (!_link.grab_nic_access())
            return;

        u32 context[2]{};

        (void) _link.read_mem(_tx.scd_base() + scd_context_queue_offset(0), context, 2);

        logs::info(
            "%s scd en=%x active=%x txfact=%x sts=%x rd=%x wr=%x ctx=%x %x cbbc=%x "
            "dram=%x",
            tag, static_cast<unsigned>(_link.read_prph(scd_en_ctrl)),
            static_cast<unsigned>(_link.read_prph(scd_active)),
            static_cast<unsigned>(_link.read_prph(scd_txfact)),
            static_cast<unsigned>(_link.read_prph(scd_queue_status_bits(0))),
            static_cast<unsigned>(_link.read_prph(scd_queue_rdptr(0))),
            static_cast<unsigned>(_link.read_prph(scd_queue_wrptr(0))),
            static_cast<unsigned>(context[0]), static_cast<unsigned>(context[1]),
            static_cast<unsigned>(_link.read(fh_mem_cbbc_queue(0))),
            static_cast<unsigned>(_link.read_prph(scd_dram_base_addr)));
        _link.release_nic_access();
        astia::log::flush();
    }

    void driver::log_scd_snapshot(const char* tag) {
        if (!_link.grab_nic_access())
            return;

        u32       context[2]{};
        const u32 rd = _link.read_prph(scd_queue_rdptr(0));

        (void) _link.read_mem(_tx.scd_base() + scd_context_queue_offset(0), context, 2);

        // Antenna configuration word checked by the 0x922 assert
        // (FUN_11960: both 0xf0000 and 0xf00000 fields must be set), plus
        // the neighbouring PHY DB config word.
        u32 ant[2]{};

        (void) _link.read_mem(0x80e564, ant, 1);
        (void) _link.read_mem(0x80e554, ant + 1, 1);

        logs::info("%s ant=%x phydbcfg=%x", tag, static_cast<unsigned>(ant[0]),
                   static_cast<unsigned>(ant[1]));

        logs::info("%s gp=%x int=%x fhint=%x tssr=%x/%x gpctrl=%x en=%x act=%x "
                   "txfact=%x sts=%x rd=%x wr=%x ctx=%x %x cbbc=%x",
                   tag, static_cast<unsigned>(_link.read(csr_gp_cntrl)),
                   static_cast<unsigned>(_link.read(csr_int)),
                   static_cast<unsigned>(_link.read(csr_fh_int_status)),
                   static_cast<unsigned>(_link.read(fh_tssr_tx_status_reg)),
                   static_cast<unsigned>(_link.read(fh_tssr_tx_error_reg)),
                   static_cast<unsigned>(_link.read_prph(scd_gp_ctrl)),
                   static_cast<unsigned>(_link.read_prph(scd_en_ctrl)),
                   static_cast<unsigned>(_link.read_prph(scd_active)),
                   static_cast<unsigned>(_link.read_prph(scd_txfact)),
                   static_cast<unsigned>(_link.read_prph(scd_queue_status_bits(0))),
                   static_cast<unsigned>(rd),
                   static_cast<unsigned>(_link.read_prph(scd_queue_wrptr(0))),
                   static_cast<unsigned>(context[0]), static_cast<unsigned>(context[1]),
                   static_cast<unsigned>(_link.read(fh_mem_cbbc_queue(0))));

        _tx.dump_slot(rd & (tx_queue::slots - 1));

        _link.release_nic_access();
        astia::log::flush();
    }

    astia::core::task<bool> driver::send_paging(const firmware_image& image,
                                                u32                   paging_size) {
        // iwl_init_paging: the sections after the paging separator are the
        // CSS page and the paging image.  The runtime image is paged, so the
        // uCode needs the paging blocks in DRAM before it can run paged code.
        usz separator = 0;

        while (separator < image.count &&
               image.sections[separator].offset != paging_separator) {
            ++separator;
        }

        if (separator + 2 >= image.count)
            co_return false;

        const span<const u8> css     = image.sections[separator + 1].data;
        const span<const u8> payload = image.sections[separator + 2].data;

        constexpr usz page_bytes  = 4096;
        constexpr usz block_bytes = 32768;

        const usz pages      = paging_size / page_bytes;
        const usz blocks     = (pages + 7) / 8;
        const usz pages_last = pages - 8 * (blocks - 1);
        const usz total      = page_bytes + blocks * block_bytes;

        if (blocks == 0 || blocks >= paging_block_max)
            co_return false;

        span<u8> host;

        u64 device = 0;

        if (!_rx_dma.region(paging_region, total, host, device))
            co_return false;

        for (usz index = 0; index < page_bytes; ++index) {
            host[index] = index < css.size() ? css[index] : 0;
        }

        for (usz index = 0; index < payload.size(); ++index) {
            const usz block  = index / block_bytes;
            const usz within = index % block_bytes;

            if (block >= blocks)
                break;

            host[page_bytes + block * block_bytes + within] = payload[index];
        }

        u32 addresses[paging_block_max]{};

        for (usz block = 0; block <= blocks; ++block) {
            const u64 address =
                device + (block == 0 ? 0 : page_bytes + (block - 1) * block_bytes);

            addresses[block] = static_cast<u32>(address >> 12);
        }

        u8 command[paging_block_cmd_bytes];

        build_paging_block_cmd((1u << 9) | (1u << 8) | pages_last, 15,
                               static_cast<u32>(blocks), addresses, blocks + 1, command);

        logs::info("paging blocks=%u last=%u dma=%llx", static_cast<unsigned>(blocks),
                   static_cast<unsigned>(pages_last),
                   static_cast<unsigned long long>(device));
        astia::log::flush();

        if (!(co_await send_mvm_command(hcmd_paging_block, 0x1,
                                        span<const u8>(command, sizeof command)))
                 .value_or(false))
            co_return false;

        // The UMAC stores the decoded iwl_fw_paging_cmd in DCCM2 (see the
        // SSTIC 2022 Intel Wi-Fi study).  Finding it proves the command was
        // accepted; a missing entry means the paging image was rejected.
        const u32 expected_flags = (1u << 9) | (1u << 8) | pages_last;

        if (_link.grab_nic_access()) {
            constexpr u32 dccm2_base = 0x880000;
            constexpr u32 dccm2_size = 0x8000;
            constexpr usz window     = 1024;

            u32  words[window]{};
            bool found = false;

            for (u32 offset = 0; offset < dccm2_size && !found; offset += window * 4) {
                const u32 remaining = dccm2_size - offset;
                const usz count     = remaining < window * 4 ? remaining / 4 : window;

                if (!_link.read_mem(dccm2_base + offset, words, count))
                    break;

                for (usz index = 0; index + 3 < count; ++index) {
                    if (words[index] != expected_flags || words[index + 1] != 15 ||
                        words[index + 2] != blocks)
                        continue;

                    logs::info("paging struct at %x: %x %x %x addr=%x",
                               static_cast<unsigned>(dccm2_base + offset + index * 4),
                               static_cast<unsigned>(words[index]),
                               static_cast<unsigned>(words[index + 1]),
                               static_cast<unsigned>(words[index + 2]),
                               static_cast<unsigned>(words[index + 3]));

                    found = true;

                    break;
                }
            }

            if (!found)
                logs::error("paging struct not found in DCCM2");

            _link.release_nic_access();
            astia::log::flush();
        }

        co_return true;
    }

    astia::core::task<bool>
    driver::send_mvm_command(u8 cmd, u8 group, span<const u8> payload, u32* status) {
        if (!_tx.send(cmd, group, payload))
            co_return false;

        const span<u8> scratch(static_cast<u8*>(_rx_scratch.data()),
                               _rx_scratch.pages() * astia::mm::heap::page_bytes);
        rx_packet      response;

        for (u32 attempt = 0; attempt < 200; ++attempt) {
            if (attempt != 0)
                _tx.ring();

            co_await astia::core::delay(1'000'000ull);

            while (_rx.next_frame(scratch, response)) {
                u32 data[6]{};

                for (usz index = 0; index < 24 && index < response.payload_length;
                     ++index) {
                    data[index / 4] |= static_cast<u32>(response.payload[index])
                                       << ((index % 4) * 8);
                }

                if (response.cmd == 0xc1 && response.group == 0)
                    capture_eapol(response);

                if (response.cmd != 0xc0 && response.cmd != 0xc1)
                    logs::info(
                        "mvm rx cmd=%x group=%x len=%u data=%x %x %x %x %x %x",
                        static_cast<unsigned>(response.cmd),
                        static_cast<unsigned>(response.group),
                        static_cast<unsigned>(response.length),
                        static_cast<unsigned>(data[0]), static_cast<unsigned>(data[1]),
                        static_cast<unsigned>(data[2]), static_cast<unsigned>(data[3]),
                        static_cast<unsigned>(data[4]), static_cast<unsigned>(data[5]));

                if (response.cmd == cmd && response.group == group) {
                    if (cmd == hcmd_shared_mem && group == group_shared_mem &&
                        parse_shared_mem_cfg(
                            span<const u8>(response.payload, response.payload_length),
                            _shared_mem))
                        logs::info("smem addr=%x size=%x page=%x page_size=%x rx=%x "
                                   "tx7=%x tx0=%x",
                                   static_cast<unsigned>(_shared_mem.shared_mem_addr),
                                   static_cast<unsigned>(_shared_mem.shared_mem_size),
                                   static_cast<unsigned>(_shared_mem.page_buff_addr),
                                   static_cast<unsigned>(_shared_mem.page_buff_size),
                                   static_cast<unsigned>(_shared_mem.rxfifo_addr),
                                   static_cast<unsigned>(_shared_mem.txfifo_size[7]),
                                   static_cast<unsigned>(_shared_mem.txfifo_size[0]));

                    if (status != nullptr) {
                        u32 value = 0;

                        if (response.payload_length >= 4)
                            value = static_cast<u32>(response.payload[0]) |
                                    (static_cast<u32>(response.payload[1]) << 8) |
                                    (static_cast<u32>(response.payload[2]) << 16) |
                                    (static_cast<u32>(response.payload[3]) << 24);

                        *status = value;
                    }

                    _tx.reclaim();

                    co_return true;
                }
            }
        }

        logs::info("mvm cmd=%x group=%x no reply", static_cast<unsigned>(cmd),
                   static_cast<unsigned>(group));
        _tx.reclaim();

        co_return false;

        co_return false;
    }

    astia::core::task<bool> driver::nvm_command(span<const u8> request, span<u8> out,
                                                u16& response_offset, u16& returned,
                                                u16& section_size, u16& status) {
        if (!_tx.send(hcmd_nvm_access, 0, request))
            co_return false;

        rx_packet      packet;
        const span<u8> scratch(static_cast<u8*>(_rx_scratch.data()),
                               _rx_scratch.pages() * astia::mm::heap::page_bytes);

        const u64 nvm_start = astia::arch::timer_ns();

        for (u32 attempt = 0; attempt < 2000; ++attempt) {
            if (!_rx.next_frame(scratch, packet)) {
                if (astia::arch::timer_ns() != 0 &&
                    astia::arch::timer_ns() - nvm_start >= 200'000'000ull)
                    break;

                co_await astia::core::delay(100'000ull);

                continue;
            }

            const bool matched = packet.cmd == hcmd_nvm_access && packet.group == 0;
            if (!matched) {
                logs::info("nvm other cmd=%x group=%x len=%u",
                           static_cast<unsigned>(packet.cmd),
                           static_cast<unsigned>(packet.group),
                           static_cast<unsigned>(packet.length));
                continue;
            }

            if (packet.payload_length < 8) {
                logs::info("nvm short len=%u first=%x",
                           static_cast<unsigned>(packet.payload_length),
                           packet.payload_length != 0
                               ? static_cast<unsigned>(packet.payload[0])
                               : 0);
                _tx.reclaim();

                co_return false;
            }

            response_offset = le16(packet.payload);
            returned        = le16(packet.payload + 2);
            section_size    = le16(packet.payload + 4);
            status          = le16(packet.payload + 6);

            logs::info(
                "nvm resp ofs=%u len=%u type=%u st=%u",
                static_cast<unsigned>(response_offset), static_cast<unsigned>(returned),
                static_cast<unsigned>(section_size), static_cast<unsigned>(status));

            const usz data   = packet.payload_length - 8;
            const usz copied = data < out.size() ? data : out.size();

            for (usz index = 0; index < copied; ++index) {
                out[index] = packet.payload[8 + index];
            }

            _tx.reclaim();

            co_return true;
        }

        if (_link.grab_nic_access()) {
            logs::info("nvm fail scd sts=%x rd=%x wr=%x",
                       static_cast<unsigned>(_link.read_prph(scd_queue_status_bits(0))),
                       static_cast<unsigned>(_link.read_prph(scd_queue_rdptr(0))),
                       static_cast<unsigned>(_link.read_prph(scd_queue_wrptr(0))));
            _link.release_nic_access();
        }

        co_return false;
    }

    astia::core::task<bool> driver::read_nvm(u16 section, u16 offset, u16 length,
                                             span<u8> out, u16& response_offset,
                                             u16& returned, u16& section_size,
                                             u16& status, u8 target) {
        u8 request[8]{};

        request[1] = target;
        request[2] = static_cast<u8>(section);
        request[3] = static_cast<u8>(section >> 8);
        request[4] = static_cast<u8>(offset);
        request[5] = static_cast<u8>(offset >> 8);
        request[6] = static_cast<u8>(length);
        request[7] = static_cast<u8>(length >> 8);

        co_return (co_await nvm_command(span<const u8>(request, sizeof request), out,
                                        response_offset, returned, section_size, status))
            .value_or(false);
    }

    astia::core::task<bool> driver::write_nvm(u16 section, u16 offset,
                                              span<const u8> data, u16& status) {
        // NVM_ACCESS write: op_code 1, target cache, then the 8-byte
        // request header followed by the payload in the same command.
        constexpr usz max_chunk = 240;

        u8 request[8 + max_chunk]{};

        const usz length = data.size() < max_chunk ? data.size() : max_chunk;

        request[0] = 1;
        request[1] = 0;
        request[2] = static_cast<u8>(section);
        request[3] = static_cast<u8>(section >> 8);
        request[4] = static_cast<u8>(offset);
        request[5] = static_cast<u8>(offset >> 8);
        request[6] = static_cast<u8>(length);
        request[7] = static_cast<u8>(length >> 8);

        for (usz index = 0; index < length; ++index) {
            request[8 + index] = data[index];
        }

        u16 response_offset = 0;
        u16 returned        = 0;
        u16 section_size    = 0;

        co_return (co_await nvm_command(span<const u8>(request, 8 + length), span<u8>(),
                                        response_offset, returned, section_size, status))
            .value_or(false);
    }

    astia::core::task<bool> driver::read_nvm_section(u16 section, span<u8> out,
                                                     u32& total) {
        u32 position = 0;

        total = 0;

        for (u32 guard = 0; guard < 1024; ++guard) {
            if (position >= out.size())
                break;

            const usz room    = out.size() - position;
            const u16 request = room < 2048 ? static_cast<u16>(room) : 2048;

            u16 response_offset = 0;
            u16 returned        = 0;
            u16 section_size    = 0;
            u16 status          = 0;

            if (!(co_await read_nvm(section, static_cast<u16>(position), request,
                                    span<u8>(out.data() + position, room),
                                    response_offset, returned, section_size, status))
                     .value_or(false))
                break;

            logs::info(
                "nvm rsp sec%u off=%u req=%u rsp_off=%u ret=%u size=%u st=%x",
                static_cast<unsigned>(section), static_cast<unsigned>(position),
                static_cast<unsigned>(request), static_cast<unsigned>(response_offset),
                static_cast<unsigned>(returned), static_cast<unsigned>(section_size),
                static_cast<unsigned>(status));

            if (status != 0 || returned == 0)
                break;

            if (section_size != 0)
                total = section_size;

            position = static_cast<u32>(response_offset) + returned;

            // iwl_nvm_read_section stops as soon as the uCode returns less
            // than the requested chunk: the section is exhausted.  Sending
            // the extra tail read only produces an error response.
            if (returned < request)
                break;
        }

        total = position;

        co_return position != 0;
    }

    void driver::detach() {
        stop_data_poll();

        if (_published != nullptr) {
            astia::wifi::unregister_device(*_published);

            _published = nullptr;
        }
    }

    bool init() {
        astia::hw::driver_handle handle{};

        return astia::di::current()
                   .resolve<astia::hw::driver_registry>()
                   ->register_driver(instance, handle, astia::hw::kernel_owner,
                                     astia::hw::driver_resource_msix |
                                         astia::hw::driver_resource_mmio |
                                         astia::hw::driver_resource_dma |
                                         astia::hw::driver_resource_async) == 0;
    }
} // namespace astia::intel8265
