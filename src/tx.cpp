#include "tx.hpp"

#include <astia/log.hpp>

#include "registers.hpp"

namespace astia::intel8265 {
    namespace {
        constexpr u32 window_size = 64;
        constexpr u32 frame_limit = 64;

        void clear(span<u8> data) {
            for (usz index = 0; index < data.size(); ++index) {
                data[index] = 0;
            }
        }
    } // namespace

    namespace {
        // One command per slot: a slot must hold the header plus the
        // largest host-command payload (the GT PHY DB sections reach
        // 2060 bytes with type and length).
        constexpr usz cmd_slot_bytes   = 4096;
        constexpr usz cmd_buffer_bytes = tx_queue::slots * cmd_slot_bytes;
        constexpr u32 dma_hi_mask      = 0xf;
    } // namespace

    bool tx_queue::send(u8 cmd, u8 group, span<const u8> payload) {
        // Commands outside the legacy group use the wide header
        // (struct iwl_cmd_header_wide): cmd, group, sequence, payload length,
        // version, reserved.
        const bool wide        = group != 0;
        const usz  header_size = wide ? 8 : 4;

        if (_cmd_host.empty() || payload.size() + header_size > cmd_slot_bytes)
            return false;

        u8* header = _cmd_host.data() + _write_ptr * cmd_slot_bytes;

        header[0] = cmd;
        header[1] = group;

        const u16 sequence =
            static_cast<u16>((queue_id & 0x1f) << 8 | (_write_ptr & 0xff));

        header[2] = static_cast<u8>(sequence);
        header[3] = static_cast<u8>(sequence >> 8);

        if (wide) {
            const u16 payload_length = static_cast<u16>(payload.size());

            header[4] = static_cast<u8>(payload_length);
            header[5] = static_cast<u8>(payload_length >> 8);
            header[6] = 0;
            header[7] = 0;
        }

        for (usz index = 0; index < payload.size(); ++index) {
            header[header_size + index] = payload[index];
        }

        u8* tfd = _tfd_host.data() + _write_ptr * tfd_bytes;

        for (usz index = 0; index < tfd_bytes; ++index) {
            tfd[index] = 0;
        }

        const usz length = payload.size() + header_size;

        // iwlwifi's host-command enqueue does not program the byte-count
        // table at all (the FIFO mode scheduler reads the TFD's TB length).
        constexpr bool program_bc = true;

        if constexpr (program_bc) {
            const usz bc_index = queue_id * bc_entries + _write_ptr;
            const u16 bc_entry = static_cast<u16>((length + 8 + 3) & ~usz{3});

            _bc_host[bc_index * bc_entry_bytes]     = static_cast<u8>(bc_entry);
            _bc_host[bc_index * bc_entry_bytes + 1] = static_cast<u8>(bc_entry >> 8);

            if (_write_ptr < 64) {
                const usz bc_dup = queue_id * bc_entries + 256 + _write_ptr;

                _bc_host[bc_dup * bc_entry_bytes]     = static_cast<u8>(bc_entry);
                _bc_host[bc_dup * bc_entry_bytes + 1] = static_cast<u8>(bc_entry >> 8);
            }
        }

        const u32 address = static_cast<u32>(_cmd_device + _write_ptr * cmd_slot_bytes);
        const u32 hi      = (static_cast<u32>(_cmd_device >> 32) & dma_hi_mask) |
                       (static_cast<u32>(length) << 4);

        tfd[3] = 1;
        tfd[4] = static_cast<u8>(address);
        tfd[5] = static_cast<u8>(address >> 8);
        tfd[6] = static_cast<u8>(address >> 16);
        tfd[7] = static_cast<u8>(address >> 24);
        tfd[8] = static_cast<u8>(hi);
        tfd[9] = static_cast<u8>(hi >> 8);

        _write_ptr = (_write_ptr + 1) & (slots - 1);

        // Ring the doorbell with NIC access held, like iwlwifi's command
        // path (iwl_pcie_set_cmd_in_flight keeps the NIC awake while the
        // command is enqueued).
        if (_link.grab_nic_access()) {
            _link.write(hbus_targ_wrptr, _write_ptr | (queue_id << 8));
            _link.release_nic_access();
        }

        return true;
    }

    void tx_queue::ring() const {
        _link.write(hbus_targ_wrptr, _write_ptr | (queue_id << 8));
    }

    namespace {
        void put_le16(u8* out, u16 value) {
            out[0] = static_cast<u8>(value);
            out[1] = static_cast<u8>(value >> 8);
        }

        void put_le32(u8* out, u32 value) {
            out[0] = static_cast<u8>(value);
            out[1] = static_cast<u8>(value >> 8);
            out[2] = static_cast<u8>(value >> 16);
            out[3] = static_cast<u8>(value >> 24);
        }
    } // namespace

    bool tx_queue::prepare_invalid() {
        if (!_invalid_host.empty())
            return true;

        if (!_dma.region(region_invalid, invalid_tfd_bytes, _invalid_host,
                         _invalid_device))
            return false;

        static constexpr u8 bad_cmd[8] = {0x06, 0x0f, 0xff, 0xff, 0x00, 0x00, 0x00, 0x00};

        for (usz index = 0; index < invalid_tfd_bytes; ++index) {
            _invalid_host[index] = bad_cmd[index];
        }

        return true;
    }

    void tx_queue::set_invalid_tfd(u8* tfd) const {
        for (usz index = 0; index < tfd_bytes; ++index) {
            tfd[index] = 0;
        }

        tfd[3] = 1;

        put_le32(tfd + 4, static_cast<u32>(_invalid_device));
        put_le16(tfd + 8, static_cast<u16>(((_invalid_device >> 32) & 0xf) |
                                           (invalid_tfd_bytes << 4)));
    }

    bool tx_queue::init_aux() {
        using logs = astia::log::context<"intel8265">;

        span<u8> tfd_host;

        u64 tfd_device = 0;

        if (!_dma.region(region_aux_tfd, slots * tfd_bytes, tfd_host, tfd_device))
            return false;

        span<u8> first_host;

        u64 first_device = 0;

        if (!_dma.region(region_aux_first, slots * aux_first_bytes, first_host,
                         first_device))
            return false;

        span<u8> data_host;

        u64 data_device = 0;

        if (!_dma.region(region_aux_data, slots * aux_slot_bytes, data_host, data_device))
            return false;

        clear(first_host);
        clear(data_host);

        if (!prepare_invalid())
            return false;

        for (u32 index = 0; index < slots; ++index) {
            set_invalid_tfd(tfd_host.data() + index * tfd_bytes);
        }

        _aux_tfd_host     = tfd_host;
        _aux_first_host   = first_host;
        _aux_data_host    = data_host;
        _aux_first_device = first_device;
        _aux_data_device  = data_device;
        _aux_write_ptr    = 0;

        if (!_link.grab_nic_access())
            return false;

        // The FH needs the aux queue's TFD ring base before the firmware
        // schedules it (iwl_trans_txq_enable_cfg writes the doorbell too).
        _link.write(fh_mem_cbbc_queue(aux_queue_id), static_cast<u32>(tfd_device >> 8));
        _link.write(hbus_targ_wrptr, aux_queue_id << 8);

        const u32 cbbc = _link.read(fh_mem_cbbc_queue(aux_queue_id));

        _link.release_nic_access();

        logs::info("aux queue tfd=%llx first=%llx data=%llx cbbc=%x",
                   static_cast<unsigned long long>(tfd_device),
                   static_cast<unsigned long long>(first_device),
                   static_cast<unsigned long long>(data_device),
                   static_cast<unsigned>(cbbc));
        astia::log::flush();

        return true;
    }

    bool tx_queue::start_aux(u8, bool, u8, u8) {
        if (_aux_tfd_host.empty() || _scd_base == 0)
            return false;

        if (!_link.grab_nic_access())
            return false;

        // Match iwl_trans_txq_enable_cfg(..., cfg = NULL): the mvm firmware
        // SCD_QUEUE_CFG command programs the SCD state; the transport only
        // resets its write pointer and rings the queue doorbell.
        _aux_write_ptr = 0;

        _link.write(hbus_targ_wrptr, aux_queue_id << 8);
        _link.release_nic_access();

        return true;
    }

    bool tx_queue::activate_aux(u8 fifo, u8 window) {
        if (_aux_tfd_host.empty() || _scd_base == 0)
            return false;

        if (!_link.grab_nic_access())
            return false;

        const u32 queue = aux_queue_id;
        const u32 base  = _scd_base;

        _link.write_prph(scd_queue_status_bits(queue), 1u << scd_queue_stts_pos_act_en);
        _link.write_prph(scd_queue_chain_sel,
                         _link.read_prph(scd_queue_chain_sel) | (1u << queue));
        _link.write_prph(scd_aggr_sel, _link.read_prph(scd_aggr_sel) & ~(1u << queue));
        _link.write(hbus_targ_wrptr, queue << 8);
        _link.write_prph(scd_queue_rdptr(queue), 0);

        const u32 zero    = 0;
        const u32 context = (window & 0x7f) | ((window & 0x7f) << 16);

        (void) _link.write_mem(base + scd_context_queue_offset(queue), &zero, 1);
        (void) _link.write_mem(base + scd_context_queue_offset(queue) + 4, &context, 1);
        _link.write_prph(scd_queue_status_bits(queue),
                         (1u << scd_queue_stts_pos_active) |
                             (static_cast<u32>(fifo) << scd_queue_stts_pos_txf) |
                             (1u << scd_queue_stts_pos_wsl) | scd_queue_stts_mask);
        _link.write_prph(scd_en_ctrl, _link.read_prph(scd_en_ctrl) | (1u << queue));
        _link.release_nic_access();

        return true;
    }

    bool tx_queue::stop_aux() {
        if (!_link.grab_nic_access())
            return false;

        const u32 queue = aux_queue_id;

        _link.write_prph(scd_en_ctrl, _link.read_prph(scd_en_ctrl) & ~(1u << queue));
        _link.write_prph(scd_queue_status_bits(queue), 1u << scd_queue_stts_pos_act_en);
        _link.write_prph(scd_aggr_sel, _link.read_prph(scd_aggr_sel) & ~(1u << queue));

        _link.release_nic_access();

        return true;
    }

    bool tx_queue::send_frame(span<const u8> frame, u8 sta_id, u32 rate_n_flags,
                              u8 sec_ctl, const u8* key, u32* slot_out) {
        if (frame.size() < 24 || _aux_tfd_host.empty())
            return false;

        const u16 fc      = static_cast<u16>(frame[0]) | static_cast<u16>(frame[1]) << 8;
        const u8  type    = static_cast<u8>((fc >> 2) & 0x3);
        const u8  subtype = static_cast<u8>((fc >> 4) & 0xf);

        usz hdr_len = 24;

        if (type == 2 && (subtype & 0x8) != 0)
            hdr_len += 2; // QoS data

        if ((type == 2 || type == 0) && (fc & 0x8000) != 0)
            hdr_len += 4; // HT control / +HTC

        if (frame.size() < hdr_len || hdr_len > 64)
            return false;

        const u32 frame_len   = static_cast<u32>(frame.size());
        const u32 payload_len = static_cast<u32>(frame.size() - hdr_len);
        const u32 slot        = _aux_write_ptr;
        const u32 tx_cmd_len  = frame_len; // iwl_mvm_set_tx_cmd: skb->len

        // dev_cmd: 4-byte iwl_cmd_header, 56-byte iwl_tx_cmd (API v6) and
        // the 802.11 header inside tx_cmd->hdr.
        u8 cmd[4 + 56 + 64]{};

        cmd[0] = 0x1c; // TX_CMD
        cmd[1] = 0;    // legacy group

        const u16 sequence = static_cast<u16>((aux_queue_id & 0x1f) << 8 | (slot & 0xff));

        cmd[2] = static_cast<u8>(sequence);
        cmd[3] = static_cast<u8>(sequence >> 8);

        u8* tx = cmd + 4;

        put_le16(tx + 0, static_cast<u16>(tx_cmd_len));

        // Match iwl_mvm_tx_csum(): the MAC header length is always placed
        // in offload_assist in 2-byte units (including the CCMP IV for
        // hardware-encrypted frames).  A 2-byte pad after an unaligned
        // header is signalled in offload_assist[13].
        const u16 mh_len = static_cast<u16>(
            hdr_len +
            (((sec_ctl & 0x07u) == 0x02u || (sec_ctl & 0x07u) == 0x03u) ? 8u : 0u));
        u16 offload_assist = static_cast<u16>((mh_len / 2) << 8);

        if (hdr_len % 4 != 0)
            offload_assist |= 1u << 13; // TX_CMD_OFFLD_PAD

        put_le16(tx + 2, offload_assist);

        const bool management = type == 0;
        u32        tx_flags   = 0x00000008u | 0x00002000u; // ACK | SEQ_CTL

        // iwl_mvm_bt_coex_tx_prio(): management frames on 2.4 GHz get BT
        // priority 3 (TX_CMD_FLG_BT_PRIO bits 11..12 = 3).
        if (management && (rate_n_flags & 0x200u) != 0)
            tx_flags |= 0x00001800u;

        if (hdr_len % 4 != 0)
            tx_flags |= 1u << 20; // TX_CMD_FLG_MH_PAD

        const bool assoc_req = management && (subtype == 0x00 || subtype == 0x02);

        put_le32(tx + 4, tx_flags);
        put_le32(tx + 12, rate_n_flags);

        tx[16] = sta_id;
        tx[17] = sec_ctl;
        tx[18] = 0; // initial_rate_index
        tx[19] = 0;

        if (key != nullptr) {
            for (usz index = 0; index < 16; ++index) {
                tx[20 + index] = key[index];
            }
        }

        put_le32(tx + 40, 0xffffffffu); // life_time infinite

        tx[49] = 60;                 // rts retry limit
        tx[50] = 15;                 // data retry limit
        tx[51] = management ? 8 : 0; // IWL_MAX_TID_COUNT / non-QoS data TID

        put_le16(tx + 52, static_cast<u16>(assoc_req ? 3 : 2));

        for (usz index = 0; index < hdr_len; ++index) {
            tx[56 + index] = frame[index];
        }

        u8* first = _aux_first_host.data() + slot * aux_first_bytes;

        for (usz index = 0; index < aux_first_bytes; ++index) {
            first[index] = 0;
        }

        for (usz index = 0; index < 20; ++index) {
            first[index] = cmd[index];
        }

        const u64 scratch =
            _aux_first_device + static_cast<u64>(slot) * aux_first_bytes + 4 + 8;

        put_le32(tx + 44, static_cast<u32>(scratch));

        tx[48] = static_cast<u8>((scratch >> 32) & 0xf);

        const usz tb1_len     = 4 + 56 + hdr_len - 20;
        const usz tb1_aligned = (tb1_len + 3) & ~usz{3};

        if (tb1_aligned != tb1_len)
            put_le32(tx + 4, tx_flags | (1u << 20)); // TX_CMD_FLG_MH_PAD

        u8* data = _aux_data_host.data() + slot * aux_slot_bytes;

        for (usz index = 0; index < 256; ++index) {
            data[index] = 0;
        }

        for (usz index = 0; index < tb1_len; ++index) {
            data[index] = cmd[20 + index];
        }

        for (usz index = 0; index < payload_len; ++index) {
            data[256 + index] = frame[hdr_len + index];
        }

        u8* tfd = _aux_tfd_host.data() + slot * tfd_bytes;

        for (usz index = 0; index < tfd_bytes; ++index) {
            tfd[index] = 0;
        }

        u8 num_tbs = 0;

        const auto set_tb = [&](u64 address, usz length) {
            const usz base = 4 + static_cast<usz>(num_tbs) * 6;

            put_le32(tfd + base, static_cast<u32>(address));
            put_le16(tfd + base + 4,
                     static_cast<u16>((static_cast<u32>(address >> 32) & 0xf) |
                                      (static_cast<u32>(length) << 4)));
            ++num_tbs;
        };

        set_tb(_aux_first_device + static_cast<u64>(slot) * aux_first_bytes, 20);
        set_tb(_aux_data_device + static_cast<u64>(slot) * aux_slot_bytes + 0,
               tb1_aligned);

        if (payload_len != 0)
            set_tb(_aux_data_device + static_cast<u64>(slot) * aux_slot_bytes + 256,
                   payload_len);

        tfd[3] = num_tbs;

        // Byte-count table entry: DWORD count, station id in bits 12..15.
        // CCMP adds the 8-byte MIC on top of the frame length, CRC and
        // delimiter, exactly like iwl_txq_gen1_update_byte_cnt_tbl().
        const u32 auth_overhead = (sec_ctl & 0x07u) == 0x02u ? 8u : 0u;
        const u32 bc_len        = (tx_cmd_len + auth_overhead + 4 + 4 + 3) / 4;
        const u16 bc_entry = static_cast<u16>(bc_len | (static_cast<u32>(sta_id) << 12));
        const usz bc_index = aux_queue_id * bc_entries + slot;

        put_le16(_bc_host.data() + bc_index * bc_entry_bytes, bc_entry);

        if (slot < 64) {
            const usz bc_dup = aux_queue_id * bc_entries + 256 + slot;

            put_le16(_bc_host.data() + bc_dup * bc_entry_bytes, bc_entry);
        }

        if (slot_out != nullptr)
            *slot_out = slot;

        _aux_write_ptr = (slot + 1) & (slots - 1);

        if (_link.grab_nic_access()) {
            _link.write(hbus_targ_wrptr, _aux_write_ptr | (aux_queue_id << 8));
            _link.release_nic_access();
        }

        return true;
    }

    void tx_queue::dump_slot(u32 slot) const {
        using logs = astia::log::context<"intel8265">;

        const u8* tfd = _tfd_host.data() + slot * tfd_bytes;

        const u32 addr = static_cast<u32>(tfd[4]) | static_cast<u32>(tfd[5]) << 8 |
                         static_cast<u32>(tfd[6]) << 16 | static_cast<u32>(tfd[7]) << 24;

        const usz bc_index = queue_id * bc_entries + slot;
        const u32 bc       = static_cast<u32>(_bc_host[bc_index * bc_entry_bytes]) |
                       static_cast<u32>(_bc_host[bc_index * bc_entry_bytes + 1]) << 8;

        if (addr < static_cast<u32>(_cmd_device) ||
            addr + 4 > static_cast<u32>(_cmd_device) + cmd_buffer_bytes) {
            logs::info("slot %x tb=%x bc=%x (outside cmd buffer)", slot, addr, bc);

            return;
        }

        const u8* hdr = _cmd_host.data() + (addr - static_cast<u32>(_cmd_device));

        logs::info("slot %x tb=%x bc=%x hdr=%x.%x seq=%x", slot, addr, bc, hdr[1], hdr[0],
                   static_cast<unsigned>(hdr[2]) | static_cast<unsigned>(hdr[3]) << 8);
        astia::log::flush();
    }

    void tx_queue::reclaim() {
        // Free the TFD the firmware finished with, like iwl_txq_free_tfd().
        u8* tfd = _tfd_host.data() + _read_ptr * tfd_bytes;

        set_invalid_tfd(tfd);

        // Drop the byte-count entries of the reclaimed TFD.  iwlwifi leaves
        // a one in them rather than zeroing them.
        const usz bc_index = queue_id * bc_entries + _read_ptr;

        _bc_host[bc_index * bc_entry_bytes]     = 1;
        _bc_host[bc_index * bc_entry_bytes + 1] = 0;

        if (_read_ptr < 64) {
            const usz bc_dup = queue_id * bc_entries + 256 + _read_ptr;

            _bc_host[bc_dup * bc_entry_bytes]     = 1;
            _bc_host[bc_dup * bc_entry_bytes + 1] = 0;
        }

        _read_ptr = (_read_ptr + 1) & (slots - 1);

        // The scheduler read pointer is hardware-owned; the driver only
        // tracks its own read index and clears the byte-count entries.
    }

    void tx_queue::reclaim_aux(u32 slot) {
        if (_aux_tfd_host.empty() || slot >= slots)
            return;

        set_invalid_tfd(_aux_tfd_host.data() + slot * tfd_bytes);

        const usz bc_index = aux_queue_id * bc_entries + slot;

        _bc_host[bc_index * bc_entry_bytes]     = 1;
        _bc_host[bc_index * bc_entry_bytes + 1] = 0;

        if (slot < 64) {
            const usz bc_dup = aux_queue_id * bc_entries + 256 + slot;

            _bc_host[bc_dup * bc_entry_bytes]     = 1;
            _bc_host[bc_dup * bc_entry_bytes + 1] = 0;
        }
    }

    bool tx_queue::init() {
        span<u8> tfd_host;

        u64 tfd_device = 0;

        if (!_dma.region(region_tfd, slots * tfd_bytes, tfd_host, tfd_device))
            return false;

        span<u8> bc_host;

        if (!_dma.region(region_bc, queue_count * bc_entries * bc_entry_bytes, bc_host,
                         _bc_device))
            return false;

        clear(bc_host);

        if (!prepare_invalid())
            return false;

        for (u32 index = 0; index < slots; ++index) {
            set_invalid_tfd(tfd_host.data() + index * tfd_bytes);
        }

        if (!_dma.region(region_cmd, cmd_buffer_bytes, _cmd_host, _cmd_device))
            return false;

        {
            using logs = astia::log::context<"intel8265">;

            logs::info("tx regions tfd=%llx cmd=%llx bc=%llx",
                       static_cast<unsigned long long>(tfd_device),
                       static_cast<unsigned long long>(_cmd_device),
                       static_cast<unsigned long long>(_bc_device));
            astia::log::flush();
        }

        clear(_cmd_host);

        _tfd_host = tfd_host;
        _bc_host  = bc_host;

        if (!_link.grab_nic_access())
            return false;

        // Tell the FH where the command queue's TFD ring lives.
        _link.write(fh_mem_cbbc_queue(queue_id), static_cast<u32>(tfd_device >> 8));

        _scd_base_before = _link.read_prph(scd_sram_base_addr);

        _link.release_nic_access();

        return true;
    }

    bool tx_queue::start(u32 scd_base) {
        _write_ptr = 0;
        _read_ptr  = 0;

        if (!_link.grab_nic_access())
            return false;

        // The uCode reports the scheduler SRAM base in the ALIVE
        // notification; SCD_SRAM_BASE_ADDR itself reads back zero once the
        // firmware runs.
        _scd_base = scd_base != 0 ? scd_base : _scd_base_before;
        if (_scd_base == 0)
            _scd_base = _link.read_prph(scd_sram_base_addr);

        const u32 base = _scd_base;

        // Reset context, TX status and translation data like
        // iwl_pcie_tx_start().  The SCD SRAM survives firmware restarts and
        // prior OS runs, so stale per-queue state must not leak into the
        // runtime scheduler.
        constexpr u32 clear_start  = scd_context_mem_lower_bound;
        constexpr u32 clear_end    = scd_trans_tbl_offset_queue(31);
        constexpr usz clear_dwords = (clear_end - clear_start) / 4;
        u32           zeros[32]{};

        for (usz cleared = 0; cleared < clear_dwords; cleared += 32) {
            const usz remaining = clear_dwords - cleared;
            const usz chunk     = remaining < 32 ? remaining : 32;

            (void) _link.write_mem(base + clear_start + static_cast<u32>(cleared * 4),
                                   zeros, chunk);
        }

        _link.write_prph(scd_dram_base_addr, static_cast<u32>(_bc_device >> 10));

        // Match iwl_trans_pcie_txq_enable() for the command queue: disable
        // the scheduler, deactivate the queue, program write/read pointers
        // and context, then enable only this queue.
        _link.write_prph(scd_en_ctrl, 0);
        _link.write_prph(scd_queue_status_bits(queue_id),
                         1u << scd_queue_stts_pos_act_en);
        _link.write(hbus_targ_wrptr, 0);
        _link.write_prph(scd_queue_rdptr(queue_id), 0);

        const u32 context = (window_size & 0x7f) | ((frame_limit & 0x7f) << 16);
        const u32 credit  = 0;

        (void) _link.write_mem(base + scd_context_queue_offset(queue_id), &credit, 1);
        (void) _link.write_mem(base + scd_context_queue_offset(queue_id) + 4, &context,
                               1);

        _link.write_prph(scd_queue_status_bits(queue_id),
                         (1u << scd_queue_stts_pos_active) |
                             (fifo << scd_queue_stts_pos_txf) |
                             (1u << scd_queue_stts_pos_wsl) | scd_queue_stts_mask);

        _link.write_prph(scd_en_ctrl, 1u << queue_id);

        // Activate the FIFOs the queues map to.
        _link.write_prph(scd_txfact, 0xff);

        // Enable the TX DMA channels the scheduler feeds.
        for (u32 channel = 0; channel < 8; ++channel) {
            _link.write(fh_tcsr_chnl_tx_config(channel),
                        fh_tx_config_dma_enable | fh_tx_credit_enable);
        }

        _link.write(fh_tx_chicken_bits_reg,
                    _link.read(fh_tx_chicken_bits_reg) | fh_tx_chicken_scd_auto_retry);

        _link.release_nic_access();

        return true;
    }
} // namespace astia::intel8265
