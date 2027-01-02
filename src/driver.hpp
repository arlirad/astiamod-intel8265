#pragma once

#include <astia/api/wifi.h>
#include <astia/core/det_task.hpp>
#include <astia/core/spinlock.hpp>
#include <astia/core/task.hpp>
#include <astia/dev/polled_irq.hpp>
#include <astia/hw/driver.hpp>
#include <astia/hw/pci.hpp>
#include <astia/net/netdev.hpp>

#include "alive.hpp"
#include "dma.hpp"
#include "mvm.hpp"
#include "platform.hpp"
#include "rx.hpp"
#include "scan.hpp"
#include "transport.hpp"
#include "tx.hpp"
#include "wifi.hpp"

namespace astia::intel8265 {
    /// BAR0 window plus the arch timer for the transport.
    class pcie_platform final : public platform {
        public:
        void attach(astia::hw::pci_mmio_region& bar);

        astia::u32 read32(astia::u32 offset) override;
        void       write32(astia::u32 offset, astia::u32 value) override;
        void       udelay(astia::u32 microseconds) override;

        private:
        volatile astia::u8* _base = nullptr;
    };

    class driver;

    /// The radio as seen by the Wi-Fi control plane.  Scan runs through
    /// the driver's mvm scan path; results come from the parsed RX
    /// management frames.
    class radio final : public astia::wifi::device {
        public:
        void attach(driver& owner) {
            _owner = &owner;
        }

        const char* name() const override {
            return "iwl8265";
        }

        bool scan() override;

        astia::usz scan_results(astia::wifi::bss_info* out, astia::usz capacity) override;

        bool connect(const char* ssid, const char* passphrase) override;

        bool disconnect() override;
        bool connected() const override;

        bool set_key(astia::u8 kind, const astia::u8* key, astia::usz length) override;

        bool eapol(const astia::u8* frame, astia::usz length) override;

        private:
        driver* _owner = nullptr;
    };

    /// PCI driver for the Intel 8265.  It owns BAR0, brings the MAC up and
    /// publishes the radio to the Wi-Fi control plane.
    class driver final : public astia::hw::driver {
        friend class radio;

        public:
        const char* name() const override;
        bool        match(const astia::hw::device_info& info) const override;

        astia::core::task<astia::i64> probe(const astia::hw::device_info& info) override;
        astia::core::task<astia::i64> start(const astia::hw::device_info& info) override;
        astia::core::task<void>       stop(const astia::hw::device_info& info) override;
        astia::core::task<void>       remove(const astia::hw::device_info& info) override;

        private:
        void                    detach();
        astia::core::task<bool> collect_alive(alive_data& out);
        void                    log_notification(const rx_packet& packet);
        u8                      capability_offset(u8 id) const;
        astia::core::task<bool> pm_reset();
        astia::core::task<bool> flr_reset();
        void                    log_device_state(const char* tag);
        void                    dump_error_table(const char* tag, u32 address);
        void                    log_power_state(const char* tag);
        void                    log_scd_state(const char* tag);

        /// Full SCD/FH snapshot at a time point: queue rd/wr/status/context,
        /// SCD enables, FH TSSR status/error, interrupt status, GP_CNTRL and
        /// the raw head TFD (iwlwifi's stuck-TX diagnostics).
        void                    log_scd_snapshot(const char* tag);
        astia::core::task<bool> send_mvm_command(u8 cmd, u8 group, span<const u8> payload,
                                                 u32* status = nullptr);
        bool                    start_scan();
        astia::core::task<bool> run_scan_async();
        usz copy_scan_results(astia::wifi::bss_info* out, usz capacity) const;

        struct key_install_request {
            u8  kind = 0;
            u8  key[16]{};
            usz length = 0;
        };

        bool                    start_connect(const char* ssid, const char* passphrase);
        astia::core::task<bool> connect_station(scan_bss target);
        bool                    disconnect_station();
        astia::core::task<bool> send_phy_context(u8 action, u8 band, u8 channel);
        bool                    send_auth_frame(const scan_bss& target);
        bool                    send_assoc_frame(const scan_bss& target);
        bool                    start_key_install(u8 kind, const u8* key, usz length);
        astia::core::task<void> drain_key_queue();
        astia::core::task<bool> install_key(key_install_request request);
        bool                    send_eapol_frame(const u8* frame, usz length);
        void                    launch_eapol_wait();
        astia::core::task<void> run_eapol_wait_async();
        void                    start_data_poll();
        void                    stop_data_poll();
        void                    poll_data();
        static void             poll_data_entry(void* context);
        static void             kick_tx(void* context);
        void                    service_tx();
        void                    handle_tx_response(const rx_packet& packet);
        void                    handle_rx_data(const rx_packet& packet);
        bool extract_eapol(const rx_packet& packet, u8* out, usz& length) const;
        void capture_eapol(const rx_packet& packet);
        bool pop_eapol(u8* out, usz& length);
        astia::core::task<bool> wait_eapol(u32 microseconds, u8* out, usz& length);
        void                    emit_eapol_event(const u8* frame, usz length);
        u32                     device_index() const;
        astia::core::task<bool> send_paging(const firmware_image& image, u32 paging_size);
        astia::core::task<bool> nvm_command(span<const u8> request, span<u8> out,
                                            u16& response_offset, u16& returned,
                                            u16& section_size, u16& status);
        astia::core::task<bool> read_nvm(u16 section, u16 offset, u16 length,
                                         span<u8> out, u16& response_offset,
                                         u16& returned, u16& section_size, u16& status,
                                         u8 target = 0);
        astia::core::task<bool> write_nvm(u16 section, u16 offset, span<const u8> data,
                                          u16& status);
        astia::core::task<bool> read_nvm_section(u16 section, span<u8> out, u32& total);

        astia::hw::pci_mmio_region    _bar;
        astia::hw::pci_device*        _pci        = nullptr;
        bool                          _bus_master = false;
        pcie_platform                 _platform;
        shared_mem_cfg                _shared_mem;
        transport                     _link{_platform};
        astia::mm::dma_buffer         _keep_warm;
        astia::mm::dma_buffer         _rx_scratch;
        astia::mm::dma_buffer         _nvm_data;
        kernel_dma_regions            _rx_dma;
        rx_queue                      _rx{_link, _rx_dma};
        tx_queue                      _tx{_link, _rx_dma};
        scan_table                    _scan;
        mutable astia::core::spinlock _scan_lock;
        u8                            _scan_running    = 0;
        u8                            _scan_cancel     = 0;
        u8                            _connect_running = 0;
        mutable astia::core::spinlock _key_lock;
        key_install_request           _key_queue[4]{};
        u8                            _key_head           = 0;
        u8                            _key_tail           = 0;
        u8                            _key_count          = 0;
        bool                          _key_worker_running = false;
        u8                            _mac[6]{};
        scan_bss                      _current{};
        bool                          _associated = false;
        bool                          _connected  = false;
        u8                            _eapol_frames[4][ASTIA_WIFI_EAPOL_MAX]{};
        u16                           _eapol_sizes[4]{};
        u8                            _eapol_head  = 0;
        u8                            _eapol_count = 0;

        // Station data plane: the netdev is an Ethernet link above the
        // 802.11 station, with CCMP offloaded to the firmware.
        astia::net::netdev     _netdev{"wln0", this};
        astia::dev::polled_irq _data_irq;
        bool                   _data_polling      = false;
        bool                   _netdev_registered = false;
        bool                   _pairwise_valid    = false;
        u8                     _pairwise_key[16]{};
        u64                    _tx_pn = 1;

        struct pending_data_tx {
            bool                   used = false;
            astia::net::tx_request request{};
        };

        pending_data_tx _pending_data_tx[astia::intel8265::tx_queue::slots]{};
        u8              _tx_frame[1600]{};
        u8              _rx_frame[1514]{};

        radio                _radio;
        astia::wifi::device* _published = nullptr;
    };

    /// Register the PCI driver.  Called from the module entrypoint.
    bool init();
} // namespace astia::intel8265
