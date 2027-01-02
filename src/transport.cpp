#include "transport.hpp"

#if defined(ASTIA_MODULE_ET_REL)
#include <astia/arch/timer.hpp>

#include "delay.hpp"
#endif

#include "registers.hpp"

namespace astia::intel8265 {
    u32 transport::read(u32 offset) {
        return _hardware.read32(offset);
    }

    void transport::write(u32 offset, u32 value) {
        _hardware.write32(offset, value);
    }

    void transport::set_bits_mask(u32 offset, u32 mask, u32 value) {
        write(offset, (read(offset) & ~mask) | value);
    }

    void transport::set_bits(u32 offset, u32 mask) {
        set_bits_mask(offset, mask, mask);
    }

    void transport::clear_bits(u32 offset, u32 mask) {
        set_bits_mask(offset, mask, 0);
    }

    bool transport::poll_bits(u32 offset, u32 bits, u32 timeout_us) {
        return poll_bits_mask(offset, bits, bits, timeout_us);
    }

    bool transport::poll_bits_mask(u32 offset, u32 bits, u32 mask, u32 timeout_us) {
        for (u32 elapsed = 0;; elapsed += poll_interval_us) {
            if ((read(offset) & mask) == (bits & mask))
                return true;

            if (elapsed >= timeout_us)
                return false;

            _hardware.udelay(poll_interval_us);
        }
    }

    bool transport::grab_nic_access() {
        if (_nic_awake)
            return true;

        set_bits(csr_gp_cntrl, gp_cntrl_mac_access_req);

        // The 8000 family needs a short settle before the clock reports.
        _hardware.udelay(2);

        if (!poll_bits_mask(csr_gp_cntrl, gp_cntrl_mac_clock_ready,
                            gp_cntrl_mac_clock_ready | gp_cntrl_going_to_sleep,
                            nic_access_timeout_us))
            return false;

        _nic_awake = true;

        return true;
    }

    void transport::release_nic_access() {
        if (!_nic_awake)
            return;

        clear_bits(csr_gp_cntrl, gp_cntrl_mac_access_req);

        _nic_awake = false;
    }

    u32 transport::read_prph(u32 address) {
        write(hbus_targ_prph_raddr, (address & prph_address_mask) | prph_command);

        return read(hbus_targ_prph_rdat);
    }

    void transport::write_prph(u32 address, u32 value) {
        write(hbus_targ_prph_waddr, (address & prph_address_mask) | prph_command);
        write(hbus_targ_prph_wdat, value);
    }

    void transport::program_fh(u32 destination, u64 dma_address, u32 bytes) {
        write(fh_tcsr_chnl_tx_config(fh_srvc_chnl), fh_tx_config_dma_pause);
        write(fh_srvc_chnl_sram_addr(fh_srvc_chnl), destination);
        write(fh_tfdib_ctrl0(fh_srvc_chnl),
              static_cast<u32>(dma_address) & fh_tfdib_dram_addr_lsb_mask);
        write(fh_tfdib_ctrl1(fh_srvc_chnl),
              (static_cast<u32>(dma_address >> 32) << fh_tfdib_reg1_addr_bitshift) |
                  bytes);
        write(fh_tcsr_chnl_tx_buf_sts(fh_srvc_chnl),
              (1u << fh_tx_buf_sts_pos_tb_num) | (1u << fh_tx_buf_sts_pos_tb_idx) |
                  fh_tx_buf_sts_tfdb_valid);
        write(fh_tcsr_chnl_tx_config(fh_srvc_chnl), fh_tx_config_dma_enable |
                                                        fh_tx_config_dma_credit_off |
                                                        fh_tx_config_cirq_host_endtfd);
    }

#if defined(ASTIA_MODULE_ET_REL)
    namespace {
        constexpr u64 poll_interval_ns = static_cast<u64>(poll_interval_us) * 1000ull;

        bool deadline_reached(u64 start, u64 timeout_ns, u64& fallback_elapsed) {
            if (start != 0) {
                const u64 now = astia::arch::timer_ns();
                if (now != 0)
                    return now - start >= timeout_ns;
            }

            fallback_elapsed += poll_interval_ns;

            return fallback_elapsed >= timeout_ns;
        }
    } // namespace

    astia::core::task<bool> transport::poll_bits_mask_async(u32 offset, u32 bits,
                                                            u32 mask, u32 timeout_us) {
        const u64 timeout_ns = static_cast<u64>(timeout_us) * 1000ull;
        const u64 start      = astia::arch::timer_ns();
        u64       elapsed    = 0;

        while (true) {
            if ((read(offset) & mask) == (bits & mask))
                co_return true;

            if (timeout_us == 0 || deadline_reached(start, timeout_ns, elapsed))
                co_return false;

            co_await astia::core::delay(poll_interval_ns);
        }
    }

    astia::core::task<bool> transport::wait_fh_tx(u32 timeout_us) {
        const u32 timeout    = timeout_us != 0 ? timeout_us : fh_tx_timeout_us;
        const u64 timeout_ns = static_cast<u64>(timeout) * 1000ull;
        const u64 start      = astia::arch::timer_ns();
        u64       elapsed    = 0;

        while (true) {
            const u32 status = read(csr_fh_int_status);

            if ((status & fh_int_tx_mask) != 0) {
                write(csr_fh_int_status, fh_int_tx_mask);

                co_return true;
            }

            if (deadline_reached(start, timeout_ns, elapsed))
                co_return false;

            co_await astia::core::delay(poll_interval_ns);
        }
    }

    void transport::enable_fw_load() {
        write(csr_int_mask, csr_int_bit_fh_tx | csr_int_bit_alive);
        write(csr_ucode_drv_gp1_clr, ucode_sw_bit_rfkill);
        write(csr_ucode_drv_gp1_clr, ucode_sw_bit_rfkill);
    }

    astia::core::task<bool> transport::wait_alive(u32 timeout_us) {
        const u32 timeout    = timeout_us != 0 ? timeout_us : alive_timeout_us;
        const u64 timeout_ns = static_cast<u64>(timeout) * 1000ull;
        const u64 start      = astia::arch::timer_ns();
        u64       elapsed    = 0;

        while (true) {
            const u32 status = read(csr_int);

            if ((status & csr_int_bit_alive) != 0) {
                write(csr_int, csr_int_bit_alive);

                co_return true;
            }

            if (deadline_reached(start, timeout_ns, elapsed))
                co_return false;

            co_await astia::core::delay(poll_interval_ns);
        }
    }
#else
    bool transport::wait_fh_tx(u32 timeout_us) {
        const u32 timeout = timeout_us != 0 ? timeout_us : fh_tx_timeout_us;

        for (u32 elapsed = 0;; elapsed += poll_interval_us) {
            const u32 status = read(csr_fh_int_status);

            if ((status & fh_int_tx_mask) != 0) {
                write(csr_fh_int_status, fh_int_tx_mask);

                return true;
            }

            if (elapsed >= timeout)
                return false;

            _hardware.udelay(poll_interval_us);
        }
    }

    void transport::enable_fw_load() {
        write(csr_int_mask, csr_int_bit_fh_tx | csr_int_bit_alive);
        write(csr_ucode_drv_gp1_clr, ucode_sw_bit_rfkill);
        write(csr_ucode_drv_gp1_clr, ucode_sw_bit_rfkill);
    }

    bool transport::wait_alive(u32 timeout_us) {
        const u32 timeout = timeout_us != 0 ? timeout_us : alive_timeout_us;

        for (u32 elapsed = 0;; elapsed += poll_interval_us) {
            const u32 status = read(csr_int);

            if ((status & csr_int_bit_alive) != 0) {
                write(csr_int, csr_int_bit_alive);

                return true;
            }

            if (elapsed >= timeout)
                return false;

            _hardware.udelay(poll_interval_us);
        }
    }
#endif

    bool transport::read_mem(u32 address, u32* out, usz dwords) {
        if (!_nic_awake || out == nullptr)
            return false;

        write(hbus_targ_mem_raddr, address);

        for (usz index = 0; index < dwords; ++index) {
            out[index] = read(hbus_targ_mem_rdat);
        }

        return true;
    }

    bool transport::write_mem(u32 address, const u32* values, usz dwords) {
        if (!_nic_awake || values == nullptr)
            return false;

        write(hbus_targ_mem_waddr, address);

        for (usz index = 0; index < dwords; ++index) {
            write(hbus_targ_mem_wdat, values[index]);
        }

        return true;
    }

    bool transport::set_hw_ready() {
        set_bits(csr_hw_if_config, hw_if_config_pci_own);

        if (!poll_bits(csr_hw_if_config, hw_if_config_pci_own, hw_ready_timeout_us))
            return false;

        set_bits(csr_mbox_set, mbox_set_os_alive);

        return true;
    }

#if defined(ASTIA_MODULE_ET_REL)
    astia::core::task<bool> transport::prepare_card_hw() {
        if (set_hw_ready())
            co_return true;

        set_bits(csr_dbg_link_pwr_mgmt, link_pwr_mgmt_disabled);
        co_await astia::core::delay(1'000'000);

        for (u32 attempt = 0; attempt < 10; ++attempt) {
            set_bits(csr_hw_if_config, hw_if_config_wake_me);

            const u64 start   = astia::arch::timer_ns();
            u64       elapsed = 0;

            while (true) {
                if (set_hw_ready())
                    co_return true;

                if (deadline_reached(start, 150'000'000ull, elapsed))
                    break;

                co_await astia::core::delay(200'000);
            }

            co_await astia::core::delay(25'000'000);
        }

        co_return false;
    }

    astia::core::task<bool> transport::apm_init() {
        // The 8265 is the 8000 family: no L0S exit timer workaround, no PLL
        // configuration, and no APMG block (apmg_not_supported).
        set_bits(csr_gio_chicken_bits, gio_chicken_l1a_no_l0s_rx);
        set_bits(csr_dbg_hpet_mem, dbg_hpet_mem_val);
        set_bits(csr_hw_if_config, hw_if_config_hap_wake);

        // iwl_pcie_nic_config: program the SKU/radio fields of
        // CSR_HW_IF_CONFIG_REG from the hardware revision and the radio
        // configuration.  The uCode reads them to identify the PHY.
        {
            const u32 hw_rev = read(csr_hw_rev);
            const u32 radio  = radio_cfg_phy_config;
            u32       value  = read(csr_hw_if_config);

            value &=
                ~(hw_if_config_mac_dash | hw_if_config_mac_step | hw_if_config_mac_si |
                  hw_if_config_radio_si | hw_if_config_phy_type | hw_if_config_phy_dash |
                  hw_if_config_phy_step);
            value |= (hw_rev & 0x3) | (((hw_rev >> 2) & 0x3) << 2);
            value |= ((radio & 0x3) << 10) | (((radio >> 4) & 0x3) << 12) |
                     (((radio >> 2) & 0x3) << 14);

            write(csr_hw_if_config, value);
        }

        // apm_config: L0S is unstable on these devices, always disable it.
        set_bits(csr_gio, gio_l0s_disabled);

        // activate_nic: D0U -> D0A, then wait for the MAC clock.
        set_bits(csr_gp_cntrl, gp_cntrl_init_done);
        _hardware.udelay(2);

        co_return (co_await poll_bits_mask_async(csr_gp_cntrl, gp_cntrl_mac_clock_ready,
                                                 gp_cntrl_mac_clock_ready,
                                                 nic_ready_timeout_us))
            .value_or(false);
    }

    bool transport::apm_stop_master() {
        set_bits(csr_reset, reset_stop_master);

        return poll_bits(csr_reset, reset_master_disabled, master_disable_timeout_us);
    }

    astia::core::task<void> transport::sw_reset() {
        set_bits(csr_reset, reset_sw_reset);
        co_await astia::core::delay(5'000'000);

        co_return astia::error_t::enone;
    }

    astia::core::task<bool> transport::stop_fh_dma() {
        if (!grab_nic_access())
            co_return false;

        // iwl_pcie_tx_stop_fh: turn off every Tx DMA channel, then wait
        // until all of them report idle.
        u32 idle_mask = 0;

        for (u32 channel = 0; channel < fh_tcsr_chnl_num; ++channel) {
            write(fh_tcsr_chnl_tx_config(channel), 0);

            idle_mask |= fh_tssr_tx_status_msk_chnl_idle(channel);
        }

        const bool tx_idle = (co_await poll_bits_mask_async(fh_tssr_tx_status_reg,
                                                            idle_mask, idle_mask, 5000))
                                 .value_or(false);

        // iwl_pcie_rx_stop: clearing the channel config turns off Rx DMA.
        write(fh_mem_rcsr_chnl0_config, 0);

        const bool rx_idle =
            (co_await poll_bits_mask_async(fh_mem_rssr_rx_status_reg,
                                           fh_rssr_chnl0_rx_status_chnl_idle,
                                           fh_rssr_chnl0_rx_status_chnl_idle, 1000))
                .value_or(false);

        release_nic_access();

        co_return tx_idle&& rx_idle;
    }
#else
    bool transport::prepare_card_hw() {
        if (set_hw_ready())
            return true;

        set_bits(csr_dbg_link_pwr_mgmt, link_pwr_mgmt_disabled);
        _hardware.udelay(1000);

        for (u32 attempt = 0; attempt < 10; ++attempt) {
            set_bits(csr_hw_if_config, hw_if_config_wake_me);

            for (u32 waited = 0; waited < 150000; waited += 200) {
                if (set_hw_ready())
                    return true;

                _hardware.udelay(200);
            }

            _hardware.udelay(25000);
        }

        return false;
    }

    bool transport::apm_init() {
        // The 8265 is the 8000 family: no L0S exit timer workaround, no PLL
        // configuration, and no APMG block (apmg_not_supported).
        set_bits(csr_gio_chicken_bits, gio_chicken_l1a_no_l0s_rx);
        set_bits(csr_dbg_hpet_mem, dbg_hpet_mem_val);
        set_bits(csr_hw_if_config, hw_if_config_hap_wake);

        // iwl_pcie_nic_config: program the SKU/radio fields of
        // CSR_HW_IF_CONFIG_REG from the hardware revision and the radio
        // configuration.  The uCode reads them to identify the PHY.
        {
            const u32 hw_rev = read(csr_hw_rev);
            const u32 radio  = radio_cfg_phy_config;
            u32       value  = read(csr_hw_if_config);

            value &=
                ~(hw_if_config_mac_dash | hw_if_config_mac_step | hw_if_config_mac_si |
                  hw_if_config_radio_si | hw_if_config_phy_type | hw_if_config_phy_dash |
                  hw_if_config_phy_step);
            value |= (hw_rev & 0x3) | (((hw_rev >> 2) & 0x3) << 2);
            value |= ((radio & 0x3) << 10) | (((radio >> 4) & 0x3) << 12) |
                     (((radio >> 2) & 0x3) << 14);

            write(csr_hw_if_config, value);
        }

        // apm_config: L0S is unstable on these devices, always disable it.
        set_bits(csr_gio, gio_l0s_disabled);

        // activate_nic: D0U -> D0A, then wait for the MAC clock.
        set_bits(csr_gp_cntrl, gp_cntrl_init_done);
        _hardware.udelay(2);

        return poll_bits(csr_gp_cntrl, gp_cntrl_mac_clock_ready, nic_ready_timeout_us);
    }

    bool transport::apm_stop_master() {
        set_bits(csr_reset, reset_stop_master);

        return poll_bits(csr_reset, reset_master_disabled, master_disable_timeout_us);
    }

    void transport::sw_reset() {
        set_bits(csr_reset, reset_sw_reset);
        _hardware.udelay(5000);
    }

    bool transport::stop_fh_dma() {
        if (!grab_nic_access())
            return false;

        // iwl_pcie_tx_stop_fh: turn off every Tx DMA channel, then wait
        // until all of them report idle.
        u32 idle_mask = 0;

        for (u32 channel = 0; channel < fh_tcsr_chnl_num; ++channel) {
            write(fh_tcsr_chnl_tx_config(channel), 0);

            idle_mask |= fh_tssr_tx_status_msk_chnl_idle(channel);
        }

        const bool tx_idle =
            poll_bits_mask(fh_tssr_tx_status_reg, idle_mask, idle_mask, 5000);

        // iwl_pcie_rx_stop: clearing the channel config turns off Rx DMA.
        write(fh_mem_rcsr_chnl0_config, 0);

        const bool rx_idle =
            poll_bits(fh_mem_rssr_rx_status_reg, fh_rssr_chnl0_rx_status_chnl_idle, 1000);

        release_nic_access();

        return tx_idle && rx_idle;
    }
#endif
} // namespace astia::intel8265
