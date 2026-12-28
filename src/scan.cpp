#include "scan.hpp"

namespace astia::intel8265 {
    namespace {
        constexpr usz mpdu_start_bytes = 4;
        constexpr usz mac_header_bytes = 24;
        constexpr usz mgmt_fixed_bytes = 12; // timestamp, interval, capability
        constexpr usz bssid_offset     = 16; // address 3 in the 802.11 header
        constexpr usz ies_offset       = mac_header_bytes + mgmt_fixed_bytes;

        constexpr u8 frame_type_mask    = 0x0c;
        constexpr u8 frame_type_mgmt    = 0x00;
        constexpr u8 frame_subtype_mask = 0xf0;
        constexpr u8 subtype_beacon     = 0x80;
        constexpr u8 subtype_probe_resp = 0x50;

        constexpr u8 ie_ssid = 0;
        constexpr u8 ie_ds   = 3;
        constexpr u8 ie_rsn  = 48;

        bool same_bssid(const u8* left, const u8* right) {
            for (usz index = 0; index < 6; ++index) {
                if (left[index] != right[index])
                    return false;
            }

            return true;
        }

        void copy_bytes(u8* destination, const u8* source, usz length) {
            for (usz index = 0; index < length; ++index) {
                destination[index] = source[index];
            }
        }
    } // namespace

    void scan_table::clear() {
        for (usz index = 0; index < scan_bss_max; ++index) {
            _entries[index] = scan_bss{};
        }

        _count = 0;
    }

    usz scan_table::count() const {
        return _count;
    }

    const scan_bss& scan_table::at(usz index) const {
        return _entries[index];
    }

    void scan_table::add_mpdu(const u8* payload, usz length) {
        if (payload == nullptr || length < mpdu_start_bytes + ies_offset)
            return;

        const u8* frame = payload + mpdu_start_bytes;

        const usz available = length - mpdu_start_bytes;

        // iwl_rx_mpdu_res_start.byte_count carries the frame length at the
        // start of the payload; trust it only within the received buffer.
        const u32 byte_count = static_cast<u32>(payload[0]) | static_cast<u32>(payload[1])
                                                                  << 8;
        const usz frame_length = byte_count < available ? byte_count : available;

        if (frame_length < ies_offset)
            return;

        const u8 type    = frame[0] & frame_type_mask;
        const u8 subtype = frame[0] & frame_subtype_mask;

        if (type != frame_type_mgmt ||
            (subtype != subtype_beacon && subtype != subtype_probe_resp))
            return;

        scan_bss parsed{};

        copy_bytes(parsed.bssid, frame + bssid_offset, sizeof parsed.bssid);

        usz position = ies_offset;

        while (position + 2 <= frame_length) {
            const u8  id    = frame[position];
            const u8  size  = frame[position + 1];
            const usz start = position + 2;

            if (start + size > frame_length)
                break;

            if (id == ie_ssid) {
                usz copy = size;
                if (copy > scan_ssid_max)
                    copy = scan_ssid_max;

                copy_bytes(parsed.ssid, frame + start, copy);

                parsed.ssid_length = static_cast<u8>(copy);
            }
            else if (id == ie_ds && size >= 1) {
                parsed.channel = frame[start];
            }
            else if (id == ie_rsn) {
                parsed.cipher = 1;

                if (size >= 8) {
                    usz       at         = 2 + 4; // version, group cipher
                    const usz pair_count = static_cast<usz>(frame[start + at]) |
                                           static_cast<usz>(frame[start + at + 1]) << 8;

                    at += 2 + pair_count * 4;

                    if (at + 2 <= size) {
                        const usz akm_count = static_cast<usz>(frame[start + at]) |
                                              static_cast<usz>(frame[start + at + 1])
                                                  << 8;

                        at += 2;

                        if (akm_count != 0 && at + 4 <= size &&
                            frame[start + at] == 0x00 && frame[start + at + 1] == 0x0f &&
                            frame[start + at + 2] == 0xac)
                            parsed.akm = frame[start + at + 3];
                    }
                }
            }

            position = start + size;
        }

        // Merge with an existing entry for the same BSSID.
        for (usz index = 0; index < _count; ++index) {
            scan_bss& entry = _entries[index];

            if (!same_bssid(entry.bssid, parsed.bssid))
                continue;

            if (parsed.ssid_length != 0 || entry.ssid_length == 0) {
                for (usz byte = 0; byte < scan_ssid_max; ++byte) {
                    entry.ssid[byte] = parsed.ssid[byte];
                }

                entry.ssid_length = parsed.ssid_length;
            }

            if (parsed.channel != 0)
                entry.channel = parsed.channel;

            if (parsed.cipher != 0)
                entry.cipher = parsed.cipher;

            if (parsed.akm != 0)
                entry.akm = parsed.akm;

            return;
        }

        if (_count >= scan_bss_max)
            return;

        _entries[_count++] = parsed;
    }
} // namespace astia::intel8265
