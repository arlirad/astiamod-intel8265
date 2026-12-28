#pragma once

#include <astia/common.hpp>

namespace astia::intel8265 {
    inline constexpr usz scan_bss_max  = 32;
    inline constexpr usz scan_ssid_max = 32;

    /// One access point discovered from REPLY_RX_MPDU (0xc1) management
    /// frames received during a scan.
    struct scan_bss {
        u8  bssid[6]{};
        u8  ssid[scan_ssid_max]{};
        u8  ssid_length = 0;
        u16 channel     = 0;
        i16 signal      = 0;
        u8  cipher      = 0; // 0 = open, 1 = RSN element present
        u8  akm         = 0; // first RSN AKM selector (2 = PSK, 1 = 802.1X)
    };

    /// BSS table filled from beacon and probe response notifications.
    class scan_table {
        public:
        void clear();

        /// Parse one REPLY_RX_MPDU (0xc1) payload: a 4-byte
        /// iwl_rx_mpdu_res_start followed by the 802.11 frame.
        void add_mpdu(const u8* payload, usz length);

        usz             count() const;
        const scan_bss& at(usz index) const;

        private:
        scan_bss _entries[scan_bss_max]{};
        usz      _count = 0;
    };
} // namespace astia::intel8265
