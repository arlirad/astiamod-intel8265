#include "scan.hpp"

#include <cstdio>

namespace {
    using astia::u16;
    using astia::u8;
    using astia::usz;
    using namespace astia::intel8265;

    int failures = 0;

    void check(bool condition, const char* text) {
        if (condition)
            return;

        std::printf("FAIL %s\n", text);
        ++failures;
    }

    struct builder {
        u8  bytes[512]{};
        usz length = 0;

        void add(const u8* data, usz size) {
            for (usz index = 0; index < size && length < sizeof bytes; ++index) {
                bytes[length++] = data[index];
            }
        }

        void add_byte(u8 value) {
            if (length < sizeof bytes)
                bytes[length++] = value;
        }

        void set_be16(usz offset, u16 value) {
            bytes[offset]     = static_cast<u8>(value);
            bytes[offset + 1] = static_cast<u8>(value >> 8);
        }

        void header(u8 subtype, const u8 bssid[6]) {
            // 802.11 management header.
            add_byte(static_cast<u8>(subtype << 4));
            add_byte(0x00);
            add_byte(0x00);
            add_byte(0x00);

            for (usz index = 0; index < 6; ++index) {
                add_byte(0xff);
            } // address 1: broadcast

            add(bssid, 6); // address 2
            add(bssid, 6); // address 3
            add_byte(0x00);
            add_byte(0x00); // sequence control

            // Fixed parameters: timestamp, beacon interval, capability.
            for (usz index = 0; index < 8; ++index) {
                add_byte(0);
            }

            add_byte(0x64);
            add_byte(0x00);
            add_byte(0x01);
            add_byte(0x00);
        }

        void ie(u8 id, const u8* data, usz size) {
            add_byte(id);
            add_byte(static_cast<u8>(size));

            for (usz index = 0; index < size; ++index) {
                add_byte(data[index]);
            }
        }

        /// Turn the frame into an REPLY_RX_MPDU payload: 4-byte res_start
        /// followed by the frame, with byte_count set to the frame length.
        static void to_mpdu(builder& frame, u8* out, usz& out_length) {
            out_length        = 0;
            out[out_length++] = static_cast<u8>(frame.length);
            out[out_length++] = static_cast<u8>(frame.length >> 8);
            out[out_length++] = 0;
            out[out_length++] = 0;

            for (usz index = 0; index < frame.length; ++index) {
                out[out_length++] = frame.bytes[index];
            }
        }
    };

    constexpr u8 bssid_1[6] = {0xe0, 0x63, 0xda, 0xee, 0x2b, 0x83};
    constexpr u8 bssid_2[6] = {0x62, 0x22, 0x32, 0x19, 0x05, 0xb6};

    void test_beacon() {
        builder frame;

        frame.header(0x08, bssid_1);

        const u8 ssid[] = "Hewelianum_Biurowa";

        frame.ie(0, ssid, 18);

        const u8 channel = 11;

        frame.ie(3, &channel, 1);

        const u8 rsn[] = {0x01, 0x00};

        frame.ie(48, rsn, 2);

        u8  mpdu[512];
        usz mpdu_length = 0;

        builder::to_mpdu(frame, mpdu, mpdu_length);

        scan_table table;

        table.add_mpdu(mpdu, mpdu_length);

        check(table.count() == 1, "one beacon is recorded");

        const scan_bss& bss = table.at(0);

        check(bss.bssid[0] == bssid_1[0] && bss.bssid[5] == bssid_1[5],
              "BSSID comes from address 3");
        check(bss.ssid_length == 18, "SSID length is parsed");
        check(bss.ssid[0] == 'H' && bss.ssid[17] == 'a', "SSID bytes are copied");
        check(bss.channel == 11, "DS parameter set gives the channel");
        check(bss.cipher == 1, "RSN element marks WPA2-PSK");
    }

    void test_probe_response_and_dedupe() {
        builder first;

        first.header(0x05, bssid_1);

        const u8 ssid[] = "open-network";

        first.ie(0, ssid, 12);

        const u8 channel = 6;

        first.ie(3, &channel, 1);

        builder second;

        second.header(0x05, bssid_1);

        const u8 empty[] = {0};

        second.ie(0, empty, 0);

        const u8 channel_2 = 6;

        second.ie(3, &channel_2, 1);

        builder third;

        third.header(0x05, bssid_2);

        const u8 hidden[] = {0};

        third.ie(0, hidden, 0);

        const u8 channel_3 = 1;

        third.ie(3, &channel_3, 1);

        u8  mpdu[512];
        usz mpdu_length = 0;

        scan_table table;

        builder::to_mpdu(first, mpdu, mpdu_length);
        table.add_mpdu(mpdu, mpdu_length);

        builder::to_mpdu(second, mpdu, mpdu_length);
        table.add_mpdu(mpdu, mpdu_length);

        check(table.count() == 1, "same BSSID merges into one entry");
        check(table.at(0).ssid_length == 12, "an empty SSID does not erase the name");
        check(table.at(0).ssid[0] == 'o', "merged entry keeps the SSID");
        check(table.at(0).cipher == 0, "no RSN element means open");

        builder::to_mpdu(third, mpdu, mpdu_length);
        table.add_mpdu(mpdu, mpdu_length);

        check(table.count() == 2, "a different BSSID adds an entry");
        check(table.at(1).ssid_length == 0, "hidden SSID is recorded as empty");
        check(table.at(1).channel == 1, "second entry keeps its own channel");
    }

    void test_ignores_other_frames() {
        builder data;

        // 802.11 data frame, not management.
        data.add_byte(0x08);
        data.add_byte(0x01);

        for (usz index = 0; index < 64; ++index) {
            data.add_byte(0);
        }

        u8  mpdu[512];
        usz mpdu_length = 0;

        builder::to_mpdu(data, mpdu, mpdu_length);

        scan_table table;

        table.add_mpdu(mpdu, mpdu_length);

        check(table.count() == 0, "data frames are ignored");

        builder short_frame;

        table.add_mpdu(short_frame.bytes, 10);
        check(table.count() == 0, "short payloads are ignored");
        table.add_mpdu(nullptr, 0);
        check(table.count() == 0, "null payload is ignored");
    }

    void test_truncated_ie() {
        builder frame;

        frame.header(0x08, bssid_1);

        const u8 ssid[] = "cut";

        frame.ie(0, ssid, 3);

        // An element whose declared length runs past the frame.
        frame.add_byte(3);
        frame.add_byte(200);
        frame.add_byte(6);

        u8  mpdu[512];
        usz mpdu_length = 0;

        builder::to_mpdu(frame, mpdu, mpdu_length);

        scan_table table;

        table.add_mpdu(mpdu, mpdu_length);

        check(table.count() == 1, "frame with a truncated element is parsed");
        check(table.at(0).ssid_length == 3, "SSID before the truncated element is kept");
        check(table.at(0).channel == 0, "truncated DS element is not applied");
    }

    void test_capacity_and_clear() {
        scan_table table;

        u8  mpdu[512];
        usz mpdu_length = 0;

        for (usz index = 0; index < scan_bss_max + 4; ++index) {
            u8 bssid[6] = {0x02, 0x00, 0x00, 0x00, 0x00, static_cast<u8>(index + 1)};

            builder frame;

            frame.header(0x08, bssid);
            builder::to_mpdu(frame, mpdu, mpdu_length);
            table.add_mpdu(mpdu, mpdu_length);
        }

        check(table.count() == scan_bss_max, "table stops at its capacity");

        table.clear();
        check(table.count() == 0, "clear empties the table");
    }
} // namespace

int main() {
    test_beacon();
    test_probe_response_and_dedupe();
    test_ignores_other_frames();
    test_truncated_ie();
    test_capacity_and_clear();

    if (failures != 0) {
        std::printf("%d failure(s)\n", failures);

        return 1;
    }

    std::printf("scan table: all checks passed\n");

    return 0;
}
