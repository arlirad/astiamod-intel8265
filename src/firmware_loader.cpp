#include "firmware_loader.hpp"

#include <astia/log.hpp>

#include "registers.hpp"

namespace astia::intel8265 {
    using logs = astia::log::context<"intel8265">;

#if defined(ASTIA_MODULE_ET_REL)
    astia::core::task<bool> firmware_loader::load(const firmware_image& image) {
        if (!_link.grab_nic_access())
            co_return false;

        // Drop any stale FH TX completion so wait_fh_tx cannot mistake it
        // for the transfer just programmed.
        _link.write(csr_fh_int_status, fh_int_tx_mask);

        // The section loader ORs section bits into FH_UCODE_LOAD_STATUS; it
        // must start from zero.  After a warm reset the previous image may
        // have left 0xffffffff there.
        logs::info("fh load status start=%x",
                   static_cast<unsigned>(_link.read(fh_ucode_load_status)));
        _link.write(fh_ucode_load_status, 0);

        _link.write_prph(prph_wfpm_gp2, 0x01010101);
        _link.write_prph(prph_release_cpu_reset, release_cpu_reset_bit);
        _link.release_nic_access();

        usz first = 0;

        if (!(co_await load_cpu(image, 1, first)).value_or(false))
            co_return false;

        _link.write(fh_ucode_load_status, 0xffff);

        if (!(co_await load_cpu(image, 2, first)).value_or(false))
            co_return false;

        _link.write(fh_ucode_load_status, 0xffffffff);

        co_return true;
    }

    astia::core::task<bool> firmware_loader::load_cpu(const firmware_image& image,
                                                      u32 cpu, usz& first) {
        u32 shift  = 0;
        u32 status = 0x1;

        if (cpu == 1) {
            shift = 0;
            first = 0;
        }
        else {
            shift = 16;

            ++first;
        }

        usz index = first;

        for (; index < image.count; ++index) {
            const firmware_section& section = image.sections[index];

            if (section.offset == cpu1_cpu2_separator ||
                section.offset == paging_separator)
                break;

            if (!(co_await load_section(section.offset, section.data)).value_or(false))
                co_return false;

            _link.write(fh_ucode_load_status,
                        _link.read(fh_ucode_load_status) | (status << shift));

            status = (status << 1) | 1;
        }

        first = index;

        co_return true;
    }

    astia::core::task<bool> firmware_loader::load_section(u32            destination,
                                                          span<const u8> data) {
        for (usz offset = 0; offset < data.size(); offset += fh_tb_max_length) {
            const usz remaining = data.size() - offset;
            const usz bytes = remaining < fh_tb_max_length ? remaining : fh_tb_max_length;

            span<u8> host;

            u64 device = 0;

            if (!_dma.allocate(bytes, host, device))
                co_return false;

            for (usz index = 0; index < bytes; ++index) {
                host[index] = data[offset + index];
            }

            const u32 chunk_destination = destination + static_cast<u32>(offset);

            // Chunks landing in the extended FW SRAM window need
            // LMPM_CHICK bit 0 set for the FH to address them; iwlwifi
            // brackets exactly those chunks with set/clear.
            const bool extended = chunk_destination >= fw_mem_extended_start &&
                                  chunk_destination <= fw_mem_extended_end;

            // Program the FH chunk with NIC access held, then release it
            // before waiting for the completion, as iwlwifi's
            // iwl_pcie_load_firmware_chunk() does.
            if (!_link.grab_nic_access()) {
                _dma.release();

                co_return false;
            }

            if (extended)
                _link.write_prph(prph_lmpm_chick, _link.read_prph(prph_lmpm_chick) |
                                                      lmpm_chick_extended_addr_space);

            _link.program_fh(chunk_destination, device, static_cast<u32>(bytes));
            _link.release_nic_access();

            const bool complete = (co_await _link.wait_fh_tx()).value_or(false);

            if (extended && _link.grab_nic_access()) {
                _link.write_prph(prph_lmpm_chick, _link.read_prph(prph_lmpm_chick) &
                                                      ~lmpm_chick_extended_addr_space);
                _link.release_nic_access();
            }

            _dma.release();

            if (!complete) {
                logs::error("fh timeout dst=%x bytes=%u dev=%llx fh_int=%x int=%x gp=%x "
                            "tssr=%x txerr=%x",
                            static_cast<unsigned>(chunk_destination),
                            static_cast<unsigned>(bytes),
                            static_cast<unsigned long long>(device),
                            static_cast<unsigned>(_link.read(csr_fh_int_status)),
                            static_cast<unsigned>(_link.read(csr_int)),
                            static_cast<unsigned>(_link.read(csr_gp_cntrl)),
                            static_cast<unsigned>(_link.read(fh_tssr_tx_status_reg)),
                            static_cast<unsigned>(_link.read(fh_tssr_tx_error_reg)));
                astia::log::flush();

                co_return false;
            }
        }

        co_return true;
    }
#else
    bool firmware_loader::load(const firmware_image& image) {
        if (!_link.grab_nic_access())
            return false;

        // Drop any stale FH TX completion so wait_fh_tx cannot mistake it
        // for the transfer just programmed.
        _link.write(csr_fh_int_status, fh_int_tx_mask);

        // The section loader ORs section bits into FH_UCODE_LOAD_STATUS; it
        // must start from zero.  After a warm reset the previous image may
        // have left 0xffffffff there.
        logs::info("fh load status start=%x",
                   static_cast<unsigned>(_link.read(fh_ucode_load_status)));
        _link.write(fh_ucode_load_status, 0);

        _link.write_prph(prph_wfpm_gp2, 0x01010101);
        _link.write_prph(prph_release_cpu_reset, release_cpu_reset_bit);
        _link.release_nic_access();

        usz first = 0;

        if (!load_cpu(image, 1, first))
            return false;

        _link.write(fh_ucode_load_status, 0xffff);

        if (!load_cpu(image, 2, first))
            return false;

        _link.write(fh_ucode_load_status, 0xffffffff);

        return true;
    }

    bool firmware_loader::load_cpu(const firmware_image& image, u32 cpu, usz& first) {
        u32 shift  = 0;
        u32 status = 0x1;

        if (cpu == 1) {
            shift = 0;
            first = 0;
        }
        else {
            shift = 16;

            ++first;
        }

        usz index = first;

        for (; index < image.count; ++index) {
            const firmware_section& section = image.sections[index];

            if (section.offset == cpu1_cpu2_separator ||
                section.offset == paging_separator)
                break;

            if (!load_section(section.offset, section.data))
                return false;

            _link.write(fh_ucode_load_status,
                        _link.read(fh_ucode_load_status) | (status << shift));

            status = (status << 1) | 1;
        }

        first = index;

        return true;
    }

    bool firmware_loader::load_section(u32 destination, span<const u8> data) {
        for (usz offset = 0; offset < data.size(); offset += fh_tb_max_length) {
            const usz remaining = data.size() - offset;
            const usz bytes = remaining < fh_tb_max_length ? remaining : fh_tb_max_length;

            span<u8> host;

            u64 device = 0;

            if (!_dma.allocate(bytes, host, device))
                return false;

            for (usz index = 0; index < bytes; ++index) {
                host[index] = data[offset + index];
            }

            const u32 chunk_destination = destination + static_cast<u32>(offset);

            // Chunks landing in the extended FW SRAM window need
            // LMPM_CHICK bit 0 set for the FH to address them; iwlwifi
            // brackets exactly those chunks with set/clear.
            const bool extended = chunk_destination >= fw_mem_extended_start &&
                                  chunk_destination <= fw_mem_extended_end;

            // Program the FH chunk with NIC access held, then release it
            // before waiting for the completion, as iwlwifi's
            // iwl_pcie_load_firmware_chunk() does.
            if (!_link.grab_nic_access()) {
                _dma.release();

                return false;
            }

            if (extended)
                _link.write_prph(prph_lmpm_chick, _link.read_prph(prph_lmpm_chick) |
                                                      lmpm_chick_extended_addr_space);

            _link.program_fh(chunk_destination, device, static_cast<u32>(bytes));
            _link.release_nic_access();

            const bool complete = _link.wait_fh_tx();

            if (extended && _link.grab_nic_access()) {
                _link.write_prph(prph_lmpm_chick, _link.read_prph(prph_lmpm_chick) &
                                                      ~lmpm_chick_extended_addr_space);
                _link.release_nic_access();
            }

            _dma.release();

            if (!complete) {
                logs::error("fh timeout dst=%x bytes=%u dev=%llx fh_int=%x int=%x gp=%x "
                            "tssr=%x txerr=%x",
                            static_cast<unsigned>(chunk_destination),
                            static_cast<unsigned>(bytes),
                            static_cast<unsigned long long>(device),
                            static_cast<unsigned>(_link.read(csr_fh_int_status)),
                            static_cast<unsigned>(_link.read(csr_int)),
                            static_cast<unsigned>(_link.read(csr_gp_cntrl)),
                            static_cast<unsigned>(_link.read(fh_tssr_tx_status_reg)),
                            static_cast<unsigned>(_link.read(fh_tssr_tx_error_reg)));
                astia::log::flush();

                return false;
            }
        }

        return true;
    }
#endif
} // namespace astia::intel8265
