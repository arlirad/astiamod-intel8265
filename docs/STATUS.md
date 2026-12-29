# Intel 8265 bring-up status

## Working on real hardware (8265 passed through to the Astia VM)

- PCI probe, BAR0 mapping, APM init, FH RX/TX queues.
- Firmware TLV parse and upload; the runtime image boots cold, its ALIVE
  notification is parsed, the MAC address comes from the WFMP registers, the
  SCD base is applied, and the radio is published to the Wi-Fi control plane.
- Host commands with the wide header (group != 0 uses the 8-byte
  `iwl_cmd_header_wide`) are answered by the runtime firmware: TX_ANT,
  PHY_CONFIGURATION, MCC_UPDATE (the reply carries the same 51-channel world
  domain as iwlwifi), FW_PAGING_BLOCK and SHARED_MEM_CFG (104-byte config
  reply).

## Fixed along the way

- TFD ring sized like iwlwifi: 128-byte TFDs, 256 slots, byte-count duplicate
  entries only for the first 64 slots, reclaimed entries left as one.
- RX frame length semantics: the length field counts the command header and
  payload, not itself.
- The command queue is started only after the ALIVE notification is consumed
  (`iwl_trans_fw_alive`), which removed the single-TFD stall.

## Host-side mvm layer (unit-tested)

- Payload builders: TX_ANT, PHY_CONFIGURATION, MCC_UPDATE, DQA_ENABLE,
  SCD_QUEUE_CFG, PHY_DB, paging block, BT config, MAC context (STA), ADD_STA.
- Captured boot and interface command order, the init engine (one command at a
  time, reply matching, error and timeout handling), and the calibration
  hand-off: NVM and PHY DB section models, NVM_ACCESS and
  CALIB_RES_NOTIF_PHY_DB parsers, a collector that copies both into owned
  storage, stash/restore across cold boots, and the captured SF_CFG payload.
- The runtime boot reads `/mod/firmware/calibration.bin`, restores it, uses its
  PHY values for PHY_CONFIGURATION and re-uploads each PHY DB section; without
  a stash it keeps the fixed bring-up values.
- Full iwlwifi command payloads for this card were captured from the
  ground-truth VM with a kprobe module on `iwl_pcie_enqueue_hcmd`.

## Hardware blockers

- The command queue stops after a few fetched TFDs. Every comparable register
  matches a healthy iwlwifi run, the firmware's last handled command is
  PHY_CONFIGURATION with no error recorded, and no queue restart, kick or
  re-arm revives it. iwlwifi itself has no SCD revive path: a stuck queue is
  handled by a firmware NMI and restart.
- A warm restart of a running uCode never releases the CPU again. Still the
  case after plain resets, a full tx_stop/rx_stop with FH idle waits, and an
  NMI-first variant all failed to boot even the init image.
- A PCI power-state reset does not change that: a guest PMCSR write really
  reaches the passed-through card (D3hot reads back 0x3 in both the GT VM
  and Astia), and D3hot-to-D0 is a device-level reset iwlwifi itself relies
  on for suspend/resume.  Replicating iwlwifi's complete handoff - SCD
  deactivate, FH TX/RX DMA stop with idle waits, MAC access release, master
  stop, software reset, INIT_DONE clear, software reset, power reset, then
  prepare/init/prepare/init - still leaves the CPU in reset: every step
  reports success and the runtime image uploads, but ALIVE never arrives.
- iwlwifi only reaches that handoff after the init image completes
  calibration (INIT_COMPLETE).  Our init image serves TX_ANT and
  PHY_CONFIGURATION right after ALIVE (two TFDs, SCD drains them) but sends
  no CALIB_RES_NOTIF_PHY_DB and no INIT_COMPLETE within 8 seconds.
  NVM_ACCESS reads of sections 0-7 get short error responses and the queue
  stops fetching afterwards; an older run read section 10 (the HW section,
  548 bytes) successfully.
- The init image also stops serving the queue once the NVM sequence has run,
  so calibration cannot yet be collected for the two-cold-boot hand-off.
- PCIe FLR is not advertised by the device.

## Warm hand-off: ground-truth runtime trace

- mmiotrace only instruments BAR mappings created while it is active:
  start it before `modprobe iwlwifi`, otherwise the whole driver is
  invisible and the trace looks empty.
- With that fixed, GT's if-up path is a complete oracle: `start_hw`
  (`apm_init`), `nic_init` (RX/TX init, keep-warm address, SCD), then the
  runtime loader. The runtime ALIVE sets CSR_INT bit 0 immediately after
  the final `FH_UCODE_LOAD_STATUS=0xffffffff` write, and the handler
  clears `INT=0x80000001`, `FH_INT=0x40030000` right after. GT's runtime
  start succeeds from the stopped init state.
- Deviations found in our hand-off and fixed to match the trace, each
  tested on the 8265:
  - Our runtime path cleared CSR_INT after the upload, which can wipe the
    sticky ALIVE bit before `wait_alive` polls it. Removing the clear did
    not start the CPU.
  - `iwl_pcie_tx_init` re-programs `FH_KW_MEM_ADDR` on every start and
    `iwl_pcie_tx_stop` deactivates the SCD fifos first; we only wrote the
    keep-warm address once at probe. Adding both did not start the CPU.
- State at the ALIVE timeout with the runtime image uploaded:
  `GP_CNTRL=0x8040005`, `HW_IF=0x18480000`, GP1=0, GP2=0, no ALIVE packet
  in the RX ring, SCD re-initialized (`rd=wr=0`), and `RELEASE_CPU_RESET`
  reads back without bit 24.
- The GT trace is kept at `/root/mmio-up.txt` on the GT disk.
- Init-image assert localized: the error event table is zero right after
  ALIVE and after NVM reads, but fills immediately after TX_ANT
  (`error_id=0x2089`, `trm_hw_status0=0x2f0`, `blink2=0x12c6e`,
  `ilink1=0x1cab2`) - the init uCode crashes on TX_ANT, which is why
  PHY_CONFIGURATION is never fetched and calibration never runs. Skipping
  TX_ANT lets PHY_CONFIGURATION through (it gets a response,
  `cmd=6a group=1 len=8`) and then asserts with `error_id=0x922` and
  `data2=0x33020303` (the PHY-SKU word).
- The PHY-SKU word decodes as valid TX/RX antennas 3/3
  (`EXT_NVM_RF_CFG_*_ANT_MSK`), matching the TX_ANT payload iwlwifi sends,
  so the antenna value itself is not the difference.  Sending TX_ANT with
  value 1 asserts identically, so the handler crash is value-independent.
- Reading all NVM sections 0-11 (as iwlwifi does) returns error responses
  for every section on that boot and does not assert; the uCode crash is
  tied to the calibration commands, not the NVM reads.
- iwlwifi's actual init payloads were captured with a kprobe on
  `iwl_mvm_send_cmd_pdu` (id, len and the first payload words):
  TX_ANT `(3)` - same as ours - and PHY_CONFIGURATION
  `(0x330018, 0x1b8e00db, 0)`.  Our trigger values `(0x88e10db,
  0xb02909b)` were wrong (they come from firmware TLV entry 0; the init
  image uses entry 1) and are corrected.  The assert is unchanged, so the
  triggers were a real mismatch but not its cause.
- GT sends both commands and its init uCode does not assert, so the
  remaining difference is not the command bytes themselves.  GT's init
  command order (15 NVM reads, then TX_ANT, PHY_CONFIGURATION, MCC) matches
  ours, and GT's calibration completes without an error.
- Skipping our init stage and our stop/reset entirely, after a GT probe
  that completed init and calibration, still gives no runtime ALIVE (the
  SCD context read back GT's leftovers, proving the device state survived).
  So the runtime start does not work merely from a completed init state
  either - the difference is in the start sequence or host-side context.
- RX DMA programming matches GT exactly (`FH_MEM_RCSR_CHNL0_CONFIG_REG =
  0x80801114`).
- NVM reads: iwlwifi stops a section as soon as the uCode returns less than
  the requested chunk; we sent an extra tail read.  Fixed.  On this card
  the first NVM read of section 0 returns an error response and every
  later read (including section 10, which works when read first) then
  errors too, while iwlwifi still gets sections 10/11 after the earlier
  errors.  The uCode NVM state machine is left in a different state by our
  sequence.
- Sending TX_ANT *before* any NVM read does not assert (but gets no reply);
  after NVM reads TX_ANT asserts with `0x2089`.  So the assert depends on
  the NVM-access state left by the read sequence.
- The uCode serves only the first NVM section read after ALIVE: reading
  section 10 first returns 548 bytes and section 11 then errors; reading
  0 first returns an error and every later section (including 10) errors.
  Delays of 5 ms between accesses do not change this.  iwlwifi's driver
  does get section 10 after the earlier section errors, so its command
  stream differs from ours in a way the uCode's NVM state machine notices.
- `FH_UCODE_LOAD_STATUS` is 0 before both the init and runtime loads (no
  stale bits from a previous image), so the read-modify-write section
  status is not corrupted.  The loader now clears it explicitly anyway.
- The uCode is ARCompact (ARC600, little-endian): the exception vector
  table at address 0 is an 8-byte-spaced `j` table and padding is
  `nop_s` (0x78e0).  A local binutils built with `--target=arc-elf32`
  disassembles the 0x0 section, so uCode analysis is now possible.
- Skipping the calibration commands entirely leaves the init uCode
  healthy (error table stays zero, SCD drains) but the runtime still does
  not start after the hand-off: the warm-restart failure is independent
  of the init uCode's state.
- Calling `apm_init` once in the hand-off start (as iwlwifi does) instead
  of twice does not change the runtime CPU start.
- First disassembly results: the "error event table" is a context-save
  record filled by a PHY-init path (format magic 6, hardware status
  registers, blink/ilink, build info), not a simple assert counter.
  `error_id` 0x2089 is computed, not a literal in the image.
- Recovered from the session database: a cold runtime boot succeeded with
  `runtime alive status=cafe ... scd=817080` and SCD `dram=33fc0`; every
  warm attempt shows `dram=0`, i.e. the runtime uCode never re-initializes
  the SCD.  The cold success used the old standalone-runtime flow, before
  the init stage existed.
- FreeBSD's independent `iwm` driver was compared (same uCode interface,
  same init->stop->runtime flow).  Two host steps from it were missing and
  are now implemented: the SKU/radio fields of `CSR_HW_IF_CONFIG_REG`
  (`0x18489000`, radio step/dash bits) and the ME handshake in the stop
  (`PREPARE|ENABLE_PME` plus link-power-mgmt toggle).  Neither changes the
  init assert or the runtime CPU start.  BSD also confirms our TFD layout,
  command queue id 0 with FIFO 7, and the RX DMA config.
- GT's complete probe-end stop (the clean version of our handoff stop) was
  compared line by line: TX DMA channel stop, RX DMA stop plus idle poll,
  SCD fifo deactivate, INT/FH_INT clears, master stop, SW reset, ownership
  retake and rfkill-only interrupt mask. Our stop now covers the same steps.
- The extended FW SRAM window (0x40000-0x57fff) needs `LMPM_CHICK` bit 0
  around those chunks; iwlwifi does this, our loader did not. Implemented,
  tested on hardware, no change in outcome.
- The init ALIVE error event table after the calibration stall reads
  `6 2089 2f0 0 12c6e 1cab2 0 0 deadbeef deadbeef 0 8052 0 0 8053 9`.
  The layout is the documented valid/error_id/pc/links/data form, but the
  error id cannot be decoded without the uCode's error strings.
- Reading the full 32 words of the table adds the uCode's own context:
  major 0x24 (36), minor 0xc8e8e144 (the 36.c8e8e144.0 build), hw_ver 0x230,
  log_pc 0x1f784, frame/stack pointer 0x816ec0, and `hcmd=0x10098` - the
  last host command header, i.e. TX_ANT with sequence 1.  The uCode
  confirms it died handling TX_ANT.
- Caveat: the D3hot PMCSR readback is the guest's view. Whether QEMU vfio
  forwards the power state to the physical card was never verified from
  the host side, so the "device-level reset" lever may have been virtual.

## Firmware reverse engineering (Ghidra + ARCompact)

- Ghidra now analyzes the init image properly: an ARCompact SLEIGH module
  is installed under `.arc-build/ghidra-config` (redirected with
  `XDG_CONFIG_HOME`), the image is imported with every section mapped at its
  real address (0x0, 0x800000, 0x410000, 0x448000, ...), and auto-analysis
  recovers 1125 functions with cross-references.  The analyzed project lives
  at `astia/ghidra-proj` (Ghidra rejects project paths containing
  dot-directories).  Java temp files must be pointed off the quota-limited
  `/tmp` with `GHIDRA_HEADLESS_JAVA_OPTIONS=-Djava.io.tmpdir=...`.
- Assert ids are 16-bit `<module><line>` values passed in r0, e.g. 0x251d,
  0x3c05, or 0x922 = module 9, line 0x22.  Module 9 is the NVM/PHY-data
  subsystem: `0x922` is an invalid antenna mask, `0x92d` is NVM cache
  overflow.
- The "error event table" at 0x813a6c is a context dump, not an error id
  table: magic 6, hardcoded major 0x24 and minor 0xc8e8e144 (build id), a
  hardcoded dump PC 0x1f784, saved r2-r9/r42/r44/r50 and hardware registers.
  `0x10098` is the saved TX_ANT command header word (cmd 0x98, group 0,
  sequence 1): it confirms the command being processed, it is not a decoded
  error.
- NVM section cache: `FUN_ram_00021834` builds it at boot from the NVM image
  at 0x448000 using the ROM layout table at 0x455ca0 (per-section
  offset/length/type).  Entries live at 0x80df28 + bank*0x140 +
  section*0x14 (banks 0-3, sections 1-0xf): +0 type, +2 offset, +4 data
  pointer, +8 length, +0xe offset copy, +0x10 index.  The data buffer starts
  at 0x805f24, the bump pointer is at 0x81400c, and the limit is 0x80df23
  (overflow asserts 0x92d).
- `FUN_ram_0002144c` appends a section to the cache and advances the bump
  pointer; it is only called from the NVM-access code around 0x1a6d4 /
  0x1a70c, which is also the only code that reads/writes 0x81400c besides
  the boot parser.
- `FUN_ram_00011960` is the 0x922 site: it reads section 0 (EEPROM) and
  section 12 (PHY SKU) through the cache, derives a TX/RX antenna mask, and
  asserts when `mask & 0x40000`, `mask & 0x400000`, `mask & 0xf0000 == 0`
  or `mask & 0xf00000 == 0`.  The failing PHY_CFG run had mask 0x33020303,
  whose 0xf00000 nibble is zero, so the antenna data the check consumes was
  missing or zero.
- The GT's own iwlmvm module (kernel 6.17.2) was disassembled: NVM_ACCESS is
  sent with the legacy id 0x88 (group 0, short header), target cache,
  2048-byte chunks - byte-identical to our request.  The wire format is not
  the difference.
- GT NVM request trace (kprobe on iwl_mvm_send_cmd, reading the inlined
  request struct from iwl_nvm_init's stack frame): sections 0-12 in order,
  one 2048-byte chunk each, except sections 3 and 4 which continue at
  offset 2048.  Sections successfully stored by GT (iwlmvm debugfs blobs
  nvm_sw/calib/prod/reg/hw/phy_sku non-empty): 1, 3, 4, 5, 10, 12.  In GT a
  failed section does not poison later reads.
- Astia with the same 0-12 sequence, on the same card right after a GT
  probe: every NVM_ACCESS response is `ofs=0 len=0 type=0x5A00|section
  st=0x100`.  TX_ANT then gets no reply and the error record fills
  (0x2089).  At that point the uCode's NVM cache looked empty for every
  section.  A later run that boots the init image and reads the cache over
  MAC access shows it is fully populated from OTP (counts a/1/18/3, bank 0
  entries for sections 1,3,4,5,6,7,10,12 with GT-identical lengths and
  data, e.g. PHY-SKU 0x33020303 0xf), yet every NVM_ACCESS read still
  returns status 0x100 (the handler's NULL-data-pointer path).  Section 0
  alone returns 2048 bytes, also with status 0x100.  The handler's lookup
  was confirmed from its disassembly as `FUN_21758(r0=type>>8,
  r1=type&0xff)` (bank, section), so the 0x100 contradicts the entries the
  host can read.  Open question: why the firmware sees a NULL entry that
  the host MAC read shows populated.
- NVM_ACCESS handler (0x1a5f4): it looks up `FUN_ram_00021758(bank,
  section)` in the cache table and returns status 0x100 when the entry's
  data pointer is NULL, 1 for an out-of-range offset/length and 2 for an
  invalid section.
- NVM cache builder `FUN_ram_00021834` parses 0x448000 using the layout
  table at 0x455ca0 and the per-bank counts at 0x457240.  In the .ucode the
  0x448000 section is zero exactly there, so the cache can only be filled
  from OTP data the firmware writes to 0x448000 at runtime.
- The 0x448000 section is an init-image SEC_INIT TLV (type 20).
  iwlwifi's `iwl_pcie_load_given_ucode_8000` loads CPU1 sections up to the
  CPU1/CPU2 separator, so the GT also starts with zeros at 0x448000; the
  OTP data appears afterwards.
- GT's NVM sections were captured from the iwlmvm debugfs blobs and are
  embedded in `nvm_gt.hpp` (sw 64 B, reg 2584 B, calib 2068 B, prod 200 B,
  hw 548 B, phy_sku 8 B) for a host-fed NVM path.
- Host-fed NVM attempt: NVM_ACCESS writes (op 1, target cache, 240-byte
  dword-aligned chunks) were sent before the reads.  The first write
  (section 1) is answered with status 0x1000, the next (section 3) with
  0x100, and the writes for sections 4/5/10/12 never get a response - the
  SCD stops after the second TFD (`rd=2`).  The 0x1000 comes from the
  handler's gate: `FUN_ram_00021438` is true only for bank 0 section 0xb,
  `FUN_ram_00021408` is the antenna check, and `FUN_ram_000217dc` reads
  MAC 0xA04C80 and fails a hardware handshake.  The init image's NVM write
  path is not usable for seeding an empty cache as-is; the seeding code is
  kept behind `seed_nvm_from_gt = false` in the driver.
- Power-cycling the 8265 host does not change the NVM result: a cold card
  still returns status 0x100 for every section, so the empty cache is not a
  warm-state artifact.
- Pre-populating the NVM cache in the loaded firmware image was tried as a
  workaround.  Placing the GT blobs at 0x805f24 stops the init image from
  reaching ALIVE (that area is used as early-boot heap/bss even though the
  NVM parser is its only static reader).  Writing the cache table entries
  alone (data pointers into otherwise untouched memory) also stops ALIVE,
  so the boot code inspects NVM cache entries before it reports ALIVE.
- The OTP/NVM hardware path is `FUN_ram_000112c0`: it gates on
  `FUN_ram_00021828()`, which reads MAC register 0xA38000 + offset and
  skips the read (error 0x4000) when nonzero; it then programs the
  0xA2C2C0/0xA2C1C0 blocks and calls `FUN_ram_00021c7c`, which polls a
  register list against expected values at 0xA38000 + addr and returns
  0x400 on a mismatch.  Callers of 0x112c0: FUN_ram_0002137c and
  FUN_ram_00011174.
- A host iwlwifi probe + remove cycle (real D3/power management, not the
  guest's virtualized PMCSR) followed by a standalone runtime load still
  gives no runtime ALIVE, so even a host-level power cycle of the function
  does not restore the CPU start.
- The complete GT NVM request dword was captured with a kprobe
  (`req0=-0x78(%bp)`): every command is `op=READ, target=0 (cache),
  section=N`, i.e. GT never accesses the OTP target or writes an NVM
  section.  The firmware must populate the cache itself at boot.
- Reading the OTP/NVM MAC registers from the GT while the firmware runs is
  not possible: `trans/mem` returns EIO and `trans/prph_reg` is refused,
  like the SCD access.  The OTP gate values cannot be compared from the
  host side with this instrumentation.
- The legacy host EEPROM/OTP interface is not wired on the 8265:
  `CSR_OTP_GP_REG`, `CSR_EEPROM_GP` and `CSR_EEPROM_REG` all read back
  0xd55555d5 (the unpopulated-register pattern, the same value as the
  `rfid` register), and a word read returns 0xd555.  The host cannot read
  the OTP contents itself; only the firmware can.
- The GT host can read device memory and PRPH registers directly: with
  `iomem=relaxed` and a small `/dev/mem` tool doing the v1 MAC-access
  handshake (request bit 3, clock-ready bit 0), HBUS_TARG_MEM/PRPH windows
  work while iwlwifi runs.  The tool is `prphtool` in `fw.img`.
- GT's 0x448000 NVM shadow read this way: counts at 0x457240 are
  10, 1, 24, 3 and the layout table lists sections 5, 6, 7, 10, 12, 1, 3, 4
  with lengths matching the debugfs NVM blobs (0x89*4 = 548 for HW, 0x286*4
  = 2584 for REG, ...).  The OTP gate registers are identical in GT and
  Astia: 0xA38000=0xbadcafe, 0xA04C80=0xff, 0xA04CCC=0xffffffff,
  0xA2C2C0=0xbadcafe.  The hardware state is therefore not the difference.
- Splicing GT's shadow into the 0x448000 section we upload (full 64 KB, or
  only the data area 0x448000-0x44A000 plus the layout tables
  0x455ca0-0x457280) stops the init image from reaching ALIVE.  The
  captured shadow is post-init runtime state, which the runtime firmware
  repurposes, so it cannot be replayed into a fresh init boot as-is.
- Holding MAC access from userspace while iwlwifi probes deadlocks the GT
  guest: the request must not be held across the driver's own MAC accesses.
- Writing an EEPROM command to CSR_EEPROM_REG can stall the PCI bus on this
  device (the read never completes); the card recovers after iwlwifi's
  reset, but the host must never issue EEPROM commands.
- The fixed-address context record (0x813a6c) cannot be read when the init
  CPU has crashed: MAC access is not granted without a live firmware, so
  the assert id remains invisible for boots that never reach ALIVE.  Even
  after re-running `prepare_card_hw`/`apm_init` in the failure path, the
  grab does not succeed.
- GT's CPU-power registers while iwlwifi runs (PRPH reads via the /dev/mem
  tool): APMG_CLK_CTRL 0x010a0000 (same as ours), APMG_CLK_EN and
  APMG_CLK_DIS 0x02880004, APMG_PCIDEV_STT 0x00000000,
  RELEASE_CPU_RESET 0x02880004 (bit 24 clear - the runtime firmware clears
  what the loader sets), WFPM_GP2 0x01010100.  Our runtime-timeout values
  (release/en/dis 0xe800010, stt 0xffffffff, gp2 0x01010101) are from a
  device whose runtime firmware never ran, so the comparison is not
  conclusive.
- iwlwifi's iwl-prph.h confirms RELEASE_CPU_RESET is at 0x300C, BIT(24),
  with the comment "write to bit 24 in order to reset the CPU".  The same
  bit works for our init image, so the runtime CPU start failure is not
  about the release value itself.
- The `arc1`/`lmac1`/`lmac2` timeout values are WFPM power-down
  notification registers and `cpu1`/`cpu2` are secure-boot CPU status
  registers - not program counters, so they do not show whether the
  runtime CPU executed.
- The standalone runtime image signals ALIVE again when the init stage is
  skipped *and* the hand-off start re-init is skipped: `runtime alive
  status=cafe scd=817080 error_tbl=811a94`, SCD `dram=1f8fc0`, APMG
  `en/dis/release=0x02880004, stt=0` (matching GT).  The extra
  `prepare_card_hw -> sw_reset -> apm_init -> prepare_card_hw` block before
  the runtime load is what had been preventing the runtime CPU from
  starting; the pre-init-stage flow never did it (`run_handoff_start =
  run_init_stage` in the driver).
- After that ALIVE the command queue serves no host command: FW_PAGING_BLOCK
  (0x4f/1), SHARED_MEM_CFG (0x0/2), TX_ANT (0x98/1), PHY_CONFIGURATION
  (0x6a/1) and MCC (0xc8/1) all get no reply, SCD `rd=1 wr=5`, the following
  NVM read and ECHO also fail, and the uCode error table shows
  `err[1]=0x71`.  This is the documented SCD command-serving ceiling,
  reproduced with the runtime image alive.
- The ceiling was then bisected with the runtime alive:
  - The uCode error table is all zero right after ALIVE.
  - FW_PAGING_BLOCK crashes the runtime uCode (`err[1]=0x71` right after it)
    and stops the queue.  Paging blocks are sent on demand when the
    firmware requests a page; sending them proactively is wrong.  It is now
    behind `send_runtime_paging = false`.
  - With paging skipped, TX_ANT is answered and the error table stays
    clean; PHY_CONFIGURATION is the next crasher (`err[1]=0x71`, hcmd word
    0x1016a).  Using GT's exact captured payload (0x330018, 0x1b8e00db,
    0x0, from mvm_dump) does not change it.
  - GT sends, in order, TX_ANT (0x198), PHY_CFG (0x16a), MCC (0x1c8), then
    the interface sequence: TX_ANT, PHY_CFG, FW_PAGING_BLOCK (0x14f),
    PHY_DB (0x16c) sections, ...  The runtime PHY_CFG in GT always runs
    after the init image has produced calibration, which the standalone
    boot does not have.

## Next steps

- SCD-internal state is not readable: debugfs, sysfs BAR0, host vfio access
  and a custom GT kernel module all fail (access races or EIO). Intel SCD
  documentation or a different instrumentation point is needed.
- Full mvm init (paging block, shared-memory config, PHY DB, DQA, MAC
  context, calibration hand-off) once the command queue can drain it.
- Then validate the control plane against the prepared AR9271 hotspot
  (WPA2-PSK `astia-secure` / `secret123`, configs in `~/hw-run/hotspot`).

## Evaluated and dropped

- Checkpoint/restore of uCode DRAM across cold boots: the driver's DMA
  allocations are not deterministic across boots (TFD ring and byte-count
  bases differ per run), so a restored snapshot would keep stale pointers
  into a previous boot's rings.
- Exact same-progress SCD SRAM diff against iwlwifi: GT cannot be frozen at
  the 2-command point, and device-internal SCD SRAM is not readable from
  userspace (debugfs, sysfs BAR0 or host vfio).
- uCode revision sweep: only 8265-34 and -36 are still published, and both
  stall identically.

## SCD ceiling: final state

- Symptom: after a clean iwlmvm init the command queue serves 3-4 host
  commands (1 when the uCode state is dirty) and then the SCD stops fetching.
  No error is recorded and every comparable register matches a healthy
  iwlwifi run.
- Concrete device resource: the firmware reports the channel-7 (host
  command) TX FIFO as 0x180 bytes versus 0x1c00 for channel 0 - the same
  magnitude as the observed command budget - so the uCode stops draining the
  command FIFO after a few frames. Queue counts are iwlwifi's: 31 queues,
  command queue 0 mapped to FIFO 7.
- The card state persists across VM boots and warm reboots; a stock iwlwifi
  init clears it.
- Ruled out: TFD size and ring, RX length semantics, queue-start ordering,
  byte-count table, queue context, SCD registers, GP_CTRL, aggregation and
  chain selects, scheduler kicks and per-command re-arm, SCD context
  clearing, FH TX credits, paging alignment, command group and header,
  firmware revision (34 and 36 behave the same), and warm restart in every
  variant including NMI-first.
- Not obtainable: SCD-internal state (debugfs, sysfs BAR0, host vfio and a
  custom ground-truth kernel module all fail), and firmware log decoding
  (current iwlwifi carries no decoder or event strings).
- iwlwifi itself has no revive path: a stuck queue is handled by a firmware
  NMI and restart.
- Conclusion: the remaining limit is uCode-internal. The hardware path is
  parked pending Intel SCD documentation or a different instrumentation
  point.

## Merged work

- astiakrn: #473 (TFD ring, RX length, queue start after ALIVE, runtime cold
  boot, radio published), #533 (mvm command layer), #557 (ADD_STA v10),
  #570 (calibration collector and stash hand-off), #627 (AP ABI),
  #645 (AP relay ABI), #651/#679 (station addressing in EAPOL),
  #692/#696/#1012/#1014/#1017/#1019/#1020 (mvm payloads, full captured
  sequence, step ids, SMEM decode, final ceiling record).
- wpad: #1 (daemon control), #2 (handshake coverage), #3 (BSS security
  match), #4 (random nonce), #5 (D-Bus scan), #6 (EAPOL group fix + harness),
  #7 (authenticator), #9/#10 (AP daemon and per-station sessions),
  #11 (relay harness), #12 (MIC rejection), #13 (station address), #14
  (session table), #15 (connection state).
- netctl: #8 (AP start/stop).
- astia: #1718 (Wi-Fi stack architecture), #1723 (AP mode design),
  #1724/#1726 (hwsim data-path note and implemented AP pieces).

## Remaining hypothesis and what would unblock it

- Hypothesis: the runtime uCode stops draining the channel-7 command FIFO
  (0x180 bytes, about 3-4 frames) after the first commands because it waits
  for state the init image normally produces (calibration results and DRAM
  hand-off), and the init-to-runtime warm restart cannot substitute for it
  because the CPU never leaves reset after a warm reset.
- Unblock: Intel SCD/CPU power documentation or a supported reset method; a
  way to run the init and runtime images in one cold boot; or a different
  instrumentation point that exposes the SCD's internal state.

## Init calibration and runtime PHY_CFG (latest)

- Host-command tables: in this firmware each group table is a plain u32
  handler array indexed by command id (not the 6-byte UMAC entry of newer
  firmware).  Init group-0/1 table at 0x453c04 (default 0x1b414):
  [0x6a]=0x1ab68 PHY_CFG, [0x6c]=0x1a838 PHY_DB, [0x88]=0x1a5f4 NVM,
  [0x98]=0x3908 TX_ANT, [0xc8]=0x1a0b4 MCC.  Runtime table at 0x452c4c
  (default 0x37580): [0x6a]=0x369bc PHY_CFG, [0x6c]=0x36140,
  [0x88]=0x35b20, [0x98]=0x76fc, [0xc8]=0x34bd0.
- Runtime PHY_CFG handler 0x369bc: copies the 12 payload bytes, calls
  FUN_0b924, FUN_4469c (which stores payload[4] at 0x80b844 and payload[8]
  at 0x80b848), sets status 1, sends the reply via FUN_37cfc, then
  FUN_29c90/FUN_295a4/FUN_29adc/FUN_38c24/FUN_188d4.  FUN_4469c calls
  FUN_394fc and FUN_2acf0; FUN_2acf0 runs nine registered callbacks from
  0x44da74, locking each with FUN_4d4e8(0x12, id, ...): id/fn =
  3/0x2b6dc, 1/0x40e90, 0/0x2eec8, 0x18/0x2ca50, 0x11/0x2a28c,
  0xc/0x2c5ac, 0x1c/0x2b364, 4/0x2d5b4, 0x13/0x2ab98.
- 0xa00c34 (read by the reply path and stored at record[38]) read 0xb000
  in every state, so the reply-space check is not what fails.
- The init PHY_CFG handler 0x1ab68 sends its reply first, then calls
  FUN_22d30 (calibration).  With the host NVM read loop skipped, the init
  image serves TX_ANT and PHY_CFG and calibration runs; it then asserts
  0x922 in FUN_11960 (antenna-mask check, record[1]=0x922).  The check
  requires bits 16-19 and 20-23 of `mask & 0x330000`, with mask built from
  the PHY-SKU word 0x33020303, PHY_CFG word0 and the static 0x80e564
  (0x330000).  With PHY_CFG word0 0x330018 the arithmetic passes, so
  another input must differ at runtime; capturing 0x80e55c..0x80e574 is
  the next step.
- Sending the host NVM read loop before calibration makes the init image
  stop serving TX_ANT/PHY_CFG, so it is behind `read_init_nvm = false`.
- Runtime PHY_CFG always crashes this standalone runtime (record written,
  then no more replies: MCC and ECHO unanswered, SCD stops).  GT's exact
  payload (0x330018, 0x1b8e00db, 0) does not change it.  With PHY_CFG
  skipped the queue keeps serving (TX_ANT, MCC and ECHO all answered).
- A host MAC write to the callback table (0x44da74+8i+4) did not change
  the table on readback; writes to that SRAM appear ineffective.  The run
  that attempted it produced a different record (r0=0x5d, hcmd word
  0x198), so the effect is unverified.
- Error record layout (0x811a94, written by FUN_3e408 from FUN_24cd8):
  [0]=6, [1]=r0, [2]=0xa04570, [3]=0xa04574, [4]=blink, [5]=r7, [6]=r3,
  [7]=r4, [8]=r5, [9]=r6, [10]=FUN_13148(), [11:12]=64-bit timestamp
  (0xa02028+0x804c7c, 0xa0202c+0x804c80), [13]=0xa02068, [14]=0xa0206c,
  [15]=1, [16]=0x24, [17]=0xc8e8e144, [18]=FUN_3a790(0x28),
  [19]=FUN_3a790(), [20]=0x3e4d8, [21:22]=stack address, [23]=0x808a58,
  [24:28]=0xa01c10..0xa01c58, [29]=0x808a58, [31]=r42, [32]=0xa04578,
  [33]=r44, [34]=r50, [35]=0xa01ce8, [36]=0x800010, [37]=packed
  r3/r1/r2 fields, [38]=0xa00c34, [39]=0xa00e34, [40]=0xa6041c,
  [41]=0xa07c44, [42]=0xa07c00.  FUN_24cd8 is an exception/error handler
  that returns; it is not a halt.
- Sending the init-phase TX_ANT and PHY_CFG with group 1 (GT's TFD ids
  0x198/0x16a, wide header) instead of group 0 gives the same replies and
  the same 0x922 assert, so the header group is not the difference.
- Measured after the calibration wait: 0x80e564 is 0, so the mask AND is
  zero.  FUN_11960's loop only keeps bits 16-23 selected by the PHY-SKU
  high byte, so this proves the value it checks in r17 had no bits
  16/17/20/21 - not the PHY_CFG word0 (0x330018) if that word really is the
  buffer's first word.  Caveat: the decompiler does not model ARCompact
  delay slots, so its argument attribution around the `bl.d` calls in
  FUN_22d30/FUN_11960 is unreliable; the payload pointer the handler
  passes to the calibration routine is the next thing to pin down.
- NVM_ACCESS follow-ups: two read passes and target=1 (which invokes the
  FUN_216e4 cache rebuild) all still return status 0x100.  Sections 1 and
  12 are provably readable by the calibration code in the same boot (their
  contents land in 0x80e560/0x80e568), so the handler's parsed section index
  must differ from the request bytes the host sends.  Next: capture the raw
  8-byte request and 8-byte response on the wire.
- ARCompact assembler built (binutils gas in .arc-build/build-arc).  A
  4-byte patch replacing the 0x922 assert call at 0x11a94 with two nop_s
  makes the init image fail to reach ALIVE (reproduced twice); restoring
  the original bytes brings ALIVE back.  So that call is executed during
  boot as well and has a side effect the boot path needs - the antenna
  check at boot fails too, and FUN_e538 is part of the recovery.
- Patching the 32-bit bne.d at 0x11a90 to `st r17,[r13,0x24]` (keeping the
  0x11a94 call) also prevents init ALIVE.  Both bytes of that 2-instruction
  sequence are behavior-critical at boot, and objdump/gas show the call sits
  in the branch delay slot (an illegal ARC construct that the firmware
  evidently relies on).  Treat the 0x922 path as boot code, not just an
  error logger.
- Complete raw-byte search of the init image: the only 0x922 immediate
  is the LIMM word `00 00 22 09` at 0x11a90 (value 0x09220000), belonging
  to the 32-bit instruction at 0x11a8c.  `cf 70` occurs 1529 times and is
  not unique, and the full 8-byte `mov r0,0x922` encoding does not occur.
  So FUN_11960 is the single 0x922 site, and the id is derived from that
  LIMM rather than loaded directly.
- GT SRAM capture succeeded after fixing MAC access (GP_CNTRL is
  BAR0+0x24, request bit 3, clock-ready bit 0, going-to-sleep bit 4; the
  first attempt read the 0xa5a5a5a0 sentinel).  GT's 0x44c84c..0x457c00
  tail holds the real NVM shadow (counts a/1/18/3).
- Host MAC writes do not stick while the uCode runs: writing 0xcafe1234
  to SRAM 0x457b00 and to DRAM 0x811b40 reads back the original values.
  Reads work, writes are dropped or blocked.
- Injecting the GT tail through the firmware image instead (extending the
  runtime 0x448000 TLV from 51276 to 95408 bytes) still gives the same
  PHY_CFG error record (r0=0x71) and the same queue wedge.  The SRAM tail
  is not the missing state.
- Delay-slot decode at 0x11a8c, verified with gas: the 32-bit word at
  0x11a90 is `bne.d 0x12000` (gas at the same address reproduces
  `00 00 22 09` exactly), and the `bl.d 0xe538` call sits in its delay
  slot (a construct gas rejects but the firmware relies on).  FUN_e538 is
  not a simple assert: it calls FUN_26064, which saves the complete CPU
  context (r3-r25, gp, blink, ilink1/2, r32-35, r42-45, mlo/mmid/mhi,
  lp_count, STATUS32, PC, DEBUG, IDENTITY, SEMAPHORE, AUX regs) into
  0x800db0..0x800e20, then FUN_12bbc, the exception handler (same shape as
  the runtime's FUN_24cd8).  So 0x922 is a software-trap assert id, and
  the boot path depends on the trap handler running.
- The exception context block is readable from the host after the stall:
  0x800d50..0x800e30 (r3-r25, gp, sp, blink, ilink1/2, r32-35, r42-45,
  mlo/mmid/mhi, lp_count, STATUS32).  Values from the 0x922 trap:
  r17=0x922, r14=0x33020303, r5=0x2275f, r6=0x207df, r13=0x1f, r11=6,
  blink=0xe54a (return into FUN_e538), ilink1=0x1cab2, STATUS32=0xa04.
  The stored "PC" (0x800e14=0x260a0) is the save routine's own address
  (`lr r0,[pc]` at 0x2609c), not a fault PC.  r17 already holding 0x922
  at the save means the assert id was live in r17 before the trap; the
  exact path that put it there is still open.
- FUN_e538 does not set r17: it only shuffles its arguments into
  r16/r15/r13/r14 around the context save.  So the saved r17=0x922 came
  from the call site's r17.  In FUN_11960 r17 is set from r0 at entry, so
  if that trap came from 0x11a94 then FUN_11960 was entered with
  r0=0x922.  Caveat: FUN_e538 is a generic exception helper with many
  callers, so the saved context cannot by itself prove the trap came from
  FUN_11960.
- Raw NVM_ACCESS responses captured: section 0 = `00 00 00 08 00 5a 00 01`
  (offset 0, length 0x800, type 0x5a00, status 0x100) and section 1 =
  `00 00 00 00 00 5a 00 01`.  The response layout is confirmed, but the
  length field differs (0x800 vs 0) although both requests ask for 2048
  bytes, so a single NULL-pointer path cannot explain both; the section-0
  response looks like it went through the copy path while still reporting
  status 0x100.
- Correction to the 0x922 site decode: gas shows `mov_s r0,0x922` encodes
  as `c3 40 00 00 22 09`, not `cf 70`.  The 16-bit word at 0x11a8e is
  therefore still unidentified (a brute force over common 16-bit forms did
  not match it), and Ghidra's `mov_s r0,0x922` label there is a misdecode.
  What is solid: 0x11a90 is the only `00 00 22 09` in the image (the LIMM
  0x09220000), and the hardware record shows r0=0x922 at the trap, so that
  LIMM is the source of the assert id with effective value 0x922.
- Zeroing the nine runtime PHY callbacks (0x44da74) in the firmware image
  prevents the runtime image from reaching ALIVE, while the original
  image reaches ALIVE and answers PHY_CFG before wedging.  The callbacks
  therefore run during boot as well, so they cannot be bisected by
  disabling them in the image.
- Operational note: a run whose uCode stays running (e.g. calibration
  stall) leaves the card unable to release the CPU for later runs; a
  vfio rebind does not recover it, a stock iwlwifi GT probe does.
- NVM response probe with sections {0, 0x20, 0}: first read of section 0
  returned length 0x800, the out-of-range 0x20 returned 0, and a second
  read of section 0 also returned 0 - all with status 0x100.  The length
  field is therefore not section-derived (it varies for the same request),
  while status 0x100 (NULL cache entry) is consistent for every section.
  iwlwifi's response struct is {offset, length, type, status}; this
  firmware fills type with the NVM size (0x5a00).
- NVM reads are not deterministic across boots.  With the first request
  being section 0x0a (HW), the handler returned 548 bytes with status 0
  and the reported NVM size was 0x5a0a; in other boots every section
  returns status 0x100 with size 0x5a00.  A 2 s settle delay does not
  change this, so the variability comes from the boot-time OTP read, not
  from our read timing.  Card state persists across boots, which is the
  likely source of the nondeterminism.
- Increasing the OTP settle delay in FUN_21710 (mov_s r0,0xa -> 0xff at
  0x21722/0x21728) prevents the init image from reaching ALIVE, so
  FUN_d900's argument is not a freely scalable delay.  FUN_21710 always
  returns 0; it only sets OTP register 0xa20818 bit 1 and runs two
  FUN_d900 waits.
- Opcode identification at 0x11a8c: neither the 16-bit form `70 cf`
  (3936 generated forms) nor a 32-bit form consuming the LIMM 0x09220000
  (4488 generated forms) could be reproduced with gas.  The four bytes
  before the LIMM (`00 c2 cf 70`) are therefore still not identified;
  Ghidra, objdump and gas each read them differently.
- The mystery at 0x11a8c is resolved: `cf 70 00 00 22 09` is
  `mov_s r0, limm` (short form 0x70cf, ARCv2EM) with LIMM 0x09220000.
  gas encodes `mov_s r0, 0x922` as exactly that LIMM (`00 00 22 09`), so
  the firmware instruction is `mov_s r0, 0x922` - the 0x922 is simply the
  argument of the following call, i.e. a trap/panic code, not an antenna
  value.  The opcode table in binutils confirms 0x70cf = mov_s b,limm.
- The call after it is a 16-bit `bl_s` (0xfe6f matches bl_s, mask
  0xf800), so the trap dispatch uses a short call whose target must be
  within ~1-2 KB.
- The 0x922 context is now fully decoded from a fresh dump of
  0x800d40..0x800e40 (probe `dump_exc_context`).  The saved block maps
  `addr = 0x800d50 + (reg - 3) * 4` for r3-r25 - verified against five
  independently known values (r5=0x2275f, r6=0x207df, r11=6, r13=0x1f,
  r14=0x33020303, r17=0x922).  The trap state: r1 (saved as r15) = 0,
  r0 (saved as r16) = 0, r2 = 0x1f, r3 = 0x33020303 (PHY-SKU),
  r17 = 0x922, blink = 0xe54a, ilink1 = 0x1cab2, STATUS32 = 0xa04.
  The error table's error_id field for this trap is 0x922.
- FUN_e538 saves the original r1 into r15 before the FUN_26064 context
  save, so the failing antenna-mask value is already host-readable; no
  firmware patch is needed to record it.  r1 = 0 explains the assert:
  `and.f 0, r1, 0xf00000` tests bits 20-23, which are all zero.
- The trap did not come from the call at 0x11a94: that site's delay slot
  sets r3 = r17 (0x922), but the saved r3 is the PHY-SKU value and the
  saved r0 is 0, while the site sets r0 = 0x922.  r17 already held 0x922
  at the trap, consistent with FUN_11960 having been entered with
  r0 = 0x922.
- This run also had TX_ANT and PHY_CFG both accepted (`init calib
  ant=1 phy=1`) yet still stalled, so the stall is not caused by those
  commands failing.
- FUN_11960 decoded end to end (DecompileEnv8265 plus instruction
  listings): 0x80e564 is statically initialized to 0x330000 (read from the
  uCode image's 0x00800000 DCCM section), and the function computes
  `0x80e564 &= uVar6` where uVar6 keeps bits 16-23 that are set in BOTH
  local_c[0] (first word of NVM section 0xc, PHY-SKU 0x33020303) AND
  uVar3.  It asserts 0x922 if bit 18 or 22 is set, or if bits 16-19 or
  20-23 are all clear.
- uVar3 = FUN_e008()'s return, and FUN_e008 (0xe008: st.aw r17..r13 then
  j_s.d [blink]) is a return-only thunk that leaves r0 unchanged;
  0x11964 bl 0xe008 is followed by 0x11968 mov_s r17,r0.  So
  uVar3 = r17 = FUN_11960's entry r0.
- FUN_11960 is called only from FUN_22d30 (0x22d6a), which passes
  `*puVar1` with puVar1 = FUN_e014() = its own entry r0 (same thunk
  pattern).  The init PHY_CFG handler calls FUN_22d30 at 0x1ab90 with
  `mov_s r0,r13` in the delay slot, and r13 is used at 0x1ab70 as a
  buffer for FUN_d3e8(r13, 0xc) - a 12-byte (PHY_CFG-sized) region.
- In the last run the first word at that pointer was 0x922, so the mask
  input lacked bits 16/17/20/21 and the assert fired with r1=0.  The
  error table confirms it happened during PHY_CFG (after-phy err0[1]=
  0x922, saved hcmd word 0x1006a = PHY_CFG seq 1), even though TX_ANT and
  PHY_CFG both returned OK (`init calib ant=1 phy=1`).  Why *r13 is
  0x922 instead of the PHY_CFG payload word is the next question.
- FUN_d3e8 is a hardware FIFO read, not a memcpy: it polls
  0xa00438 (byte count) and copies r1 bytes from the FIFO data register
  into r0.  The PHY_CFG handler fills a 12-byte stack buffer this way and
  passes it (via FUN_22d30) to FUN_11960's antenna-mask check.
- Reply payloads captured with the new driver logging: TX_ANT reply =
  {0,0}, PHY_CFG reply = {1,0} (cmd=6a group=0 len=8).  Our PHY_CFG
  request word0 is 0x330018 (put_le32).  None of these is 0x922, so the
  0x922 seen at the stack buffer came out of the FIFO read itself, not
  from the request or reply bytes we send.
- NVM status 0x100 partially explained: the cache holds sections 1-0xf
  only (per the entry layout), so a request for section 0 can never
  succeed - its 0x100 is correct behavior, not a bug.  Section 10 did
  return data when it was the first request of the boot, while later
  requests in the same boot returned 0x100, which suggests the handler is
  stateful/one-shot rather than the cache being empty.  Next probe: send
  one section only, then the same section twice, to separate "first
  request works" from "section 10 works".
- iwlwifi's init sequence read from source: after INIT ALIVE it reads the
  NVM from the init image (NVM_ACCESS), sends TX_ANT with the NVM-derived
  valid antenna mask, sends PHY_CFG, and completes the calibration wait
  only on INIT_COMPLETE_NOTIF (cmd 4); CALIB_RES_NOTIF_PHY_DB packets are
  collected but do not complete it.  Our runs receive no cmd 4, so the
  init image's calibration never finishes.
- NVM probe {10,10}: the first read of section 10 returned 548 bytes
  with status 0, the second read of the SAME section returned status
  0x100.  Handler disassembly shows status 0x100 is set at 0x1a686 when
  the cache entry's data pointer ([entry+4]) is zero, so the entry was
  emptied after the successful read: NVM_ACCESS is a consume-on-read
  interface and each section can be read once per boot.  This matches
  iwlwifi, which reads every section exactly once (chunk-level repeats
  only for sections larger than 2048 bytes).
- The request parser (0x1a5f4): reads 4 bytes, then 0x14 bytes into the
  stack; op_code=[sp], target=[sp+1], type=[sp+2..3], offset=[sp+4..5],
  length=[sp+6..7].  Lookup is FUN_21758(bank=type>>8, section=type&0xff).
  target==1 && op==0 triggers the cache rebuild (FUN_216e4).  Read path
  copies from data+offset, clamped to the entry length, into the reply.
- PHY-SKU host read works when it is the first NVM request: section 12
  returned 8 bytes, first word 0x33020303.  With that read done before
  calibration, PHY_CFG is no longer served (phy=0), so the host NVM read
  must not precede TX_ANT/PHY_CFG.
- In a run with PHY_CFG served (no host NVM read), the NVM globals after
  the stall show the calibration's own lookups SUCCEEDED: 0x80e568 =
  0x33020303 (PHY-SKU word), 0x80e570/0x80e574 nonzero (second section),
  while 0x80e564 = 0 (antenna mask failed).  So the NVM cache was healthy
  and the failing input is the value read from the command FIFO into the
  stack buffer (uVar3 = 0x922, bits 1/5/8/11 only).
- Stack scan around the trap (0x816000..0x818000, probe
  `dump_exc_context`) found the 12-byte-buffer pattern with 0x922 as word
  0 and 3 (the TX_ANT mask we send) as word 1, next to PHY-SKU values.
  The DCCM init data contains no 0x922 anywhere, and the only 0x922
  immediate in the code is the assert's own LIMM at 0x11a90 - so the
  0x922 on the stack was produced at runtime by the FIFO stream, not
  stale static data.  The FIFO read at 0x1ab70 apparently does not yield
  the PHY_CFG payload {0x330018, 0x1b8e00db, 0}; it looks like a stream
  that contains the TX_ANT data too, i.e. the read may span command
  boundaries.
- The 12-byte read in the PHY_CFG handler is FUN_d3e8(dest=sp, len=0xc,
  src=r38): r38 is an ARC extension register used as an ABI argument,
  set by the command dispatcher before the handler is called, so the
  source is a pointer argument, not a hard-coded FIFO address.  The
  command table at 0x453c04 has no literal pointer anywhere in the image
  (the dispatcher must compute or inherit it), so the dispatcher has not
  been located yet.  Next: find the dispatcher (the code that reads the
  host-command header and calls the handler indirectly) and see what it
  puts in r38 - that identifies the buffer whose first word is 0x922.
- NVM probe {12,1,10}: only the first request succeeded (section 12,
  0x33020303); sections 1 and 10 failed afterwards.  A 1 s delay between
  requests does not change it.  So the handler serves exactly ONE
  NVM_ACCESS request per boot - not per-section consumption, not a
  timing race.
- In the same boots, TX_ANT and PHY_CFG also fail after an NVM read
  (ant=0 phy=0), so the effect is broader than NVM: the command stream is
  desynchronized after the first NVM request.  The NVM handler reads
  4 bytes then 0x14 bytes from the command stream for a request that is
  only 12 bytes on the wire (4-byte header + 8-byte struct), which would
  consume 12 bytes of the next command.  Next: verify FUN_dff0/FUN_d508
  framing to confirm the over-read and find iwlwifi's corresponding
  padding.
- r38/r39 are pointer arguments in this ABI (source buffer / FIFO data
  register).  hcmd_0x12ffc (created at 0x12ffc) is a TX kick loop:
  copies bytes to *r39, then programs 0xa0000008, 0xa02cc0, 0xa00c08,
  0xa00c1c, 0xa01d98.
- Request framing verified: the NVM handler reads 4 bytes (FUN_dff0,
  header) then 8 bytes (FUN_d508 with r1 still 4 halfwords) = exactly
  our 12-byte request.  FUN_d508(dest,count) copies count halfwords from
  the FIFO.  So there is no over-read and no stream desync from framing.
- Cache-entry dump (probe reads 0x80df28+section*0x14 and 0x81400c bump):
  right after section 12's SUCCESSFUL read, its entry is all zero and
  bump is 0.  The recorded layout may be stale or the cache torn down
  after the read.  Need a dump BEFORE the first request to compare.
- FUN_21758 decompiled: it returns 0x80df28 + section*0x14 + bank*0x140
  for section < 0x10 (NULL otherwise), so the documented entry layout is
  correct.  Yet host reads at those addresses return all zero both
  before and after a successful NVM lookup, and the bump pointer
  0x81400c reads 0 while the uCode clearly finds section data.  The
  read_mem success flag was not logged, so the next suspect is the host
  DCCM read / address translation at those addresses (0x80e540 reads
  real data in the same run), not the cache layout.
- The NVM cache entry region is NOT host-readable while the uCode runs:
  read_mem at 0x80de00..0x80e1ff returns false (the earlier zero dumps
  were failed reads, not empty entries).  0x80e540 and 0x813a6c read
  fine, so the MAC window is address-selective.  Direct inspection of
  the cache is therefore closed.
- Open alternative for the runtime PHY wedge: capture GT's PHY DB
  command payloads (iwl_send_phy_db_data -> PHY_DB_CMD 0x6c) from the GT
  VM's guest RAM (QEMU monitor pmemsave), then replay them to the runtime
  image.  This would bypass the need for a completed init calibration.
- GT PHY DB fully captured from iwlwifi_dev_hcmd trace records (17
  commands: CFG 36 B, CALIB_NCH 4 B, PAPD x7 1552 B, TXP x8 2056 B,
  27420 bytes) and embedded as modules/intel8265/phy_db_gt.hpp
  (source: GT VM trace, /tmp/opencode/phy-db-gt.bin).
- The PHY_DB wire format was wrong: stock iwlwifi sends
  [header][u32 length = 4 + data][u16 type][u16 data length][data]
  while build_phy_db_cmd sent [header][u16 type][u16 length][data].
  Fixed (phy_db_header_bytes is now 8) and the unit test updated.
- Replaying GT's PHY DB to the runtime (standalone runtime, PHY_CFG after
  it): the runtime reaches ALIVE, the FIRST PHY_DB command is answered,
  and every following command goes unanswered (SCD rd=2 wr=5).  Same
  pattern with the corrected format.  The RX path does ring the RBD
  doorbell in advance(), so a simple RX-recycle stall is not proven.
- Replay run detail: TX_ANT answered, PHY_DB type 1 answered, then an
  unsolicited cmd=2 group=0 len=24 frame arrived and the uCode stopped
  serving (next PHY_DB got no reply, then the TX ring filled).  The error
  record written in that run has id 0x38.  iwlwifi's runtime order
  (TX_ANT -> PHY DB -> PHY_CFG) matches ours, so the assert is not an
  ordering mistake; the cmd=2 frame is the last thing the uCode does
  before going quiet.
- Runtime 0x38 record decoded: 0x24d90 is a label inside FUN_24cd8
  (entered by a conditional jump at 0x24d80), not a function.  FUN_24cd8
  reads the exception return info (FUN_1884c -> r0:r1), writes the
  0x811a94 record with FUN_3e408(r0, blink, ilink1, ilink2, ...), runs
  recovery, and returns.  The 0x38 id is the incoming r0 at exception
  entry - it is not derived in the handler.
- The unsolicited frame after the first PHY_DB is cmd=2 group=0 len=24
  (likely REPLY_ERROR), after which the uCode goes quiet; the record id
  0x38 is written in that same run.
- Runtime trap sites enumerated (new Ghidra script ScanTrap8265):
  0xd8 flag 1, 0x24d00 flag 0, 0x3ad5e flag 6, 0x3ad66 flag 0.  The
  sequence 0x3ad56 nop x4, flag 6, sleep 0, flag 0, b 0x3ad56 is a halt
  trampoline, and the error record's r7 field is 0x3ad66 - the halt loop
  address.  The normal path branches over it at 0x3ad4c.  So the runtime
  ends up in the firmwares halt loop after the PHY_DB error, and the
  0x38 record is an exception taken around it.
- Host-side NIC access is not held during long waits (grab/release are
  scoped per operation), so MAC-access starvation of the uCode is ruled
  out as the reason it stops serving.
- The runtime halt trampoline (0x3ad50 push blink; bl 0x5d34; nops;
  flag 6; sleep 0; flag 0; loop) has NO static reference in the image -
  neither a branch nor a data word pointing at 0x3ad50/0x3ad56/0x3ad5e/
  0x3ad66 - so it is entered through a computed path Ghidra cannot see.
  The error record's ilink1 field (record[5]) = 0x3ad66 is the
  interrupt return address inside the halt loop, i.e. an interrupt taken
  while halted - not the halt's cause.
- Correction: the PHY_DB wire format was NOT wrong.  Group-1 commands use
  the 8-byte wide header (cmd, group, seq16, len16, version16), and GT's
  trace shows [wide hdr len=payload][u16 type][u16 size][data] - exactly
  what build_phy_db_cmd produced originally.  The "u32 length" reading
  was a misread of len16+version16.  The temporary format change was
  reverted (phy_db_header_bytes back to 4, unit test restored).
- FUN_1884c in the runtime is a register-save thunk (st.aw r18..r13,
  j_s.d [blink]); the 0x811a94 record id 0x38 is the incoming r0 at
  exception entry, not derived from any register read.
- r38 is a pure ABI source-pointer argument: a full instruction scan
  (new script ScanReg8265) finds 54 uses, ALL of them `[r38]` reads - no
  analyzed instruction writes r38.  It must be set by the command RX
  path that Ghidra has not turned into a function.
- The host-command table address 0x453c04 is never materialized as an
  immediate in decoded code (FindImm8265), on top of the earlier raw-byte
  search - so the dispatcher reaches the table through a computed base.
- GT 4G RAM dump (QEMU pmemsave: ram-lo.bin/ram-hi.bin on tymkgurl,
  taken with stock iwlwifi running) contains neither {0x922,3,0,
  0x33020303} nor {0x922,0,0,0xe558}: the 0x922 stack patterns seen in
  our failing run are not normal GT structures (caveat: the GT dump is
  from the runtime phase, so init-phase leftovers would be gone anyway).
- r38 scan + table-address immediate search recorded above; the
  remaining systematic option is a GT-vs-Astia DCCM/DRAM differential
  capture around the runtime PHY_CFG.
- Recording-r38 patch feasibility: `st r38,[r2]` and `mov r2,imm` do
  assemble, but the init image has NO code cave - Cave8265 (zero words
  outside instructions/data/functions) finds nothing at NEED=24 or 16,
  and a whole-image scan has no zero run >= 24 bytes at all.  A 16-byte
  patch would have to overwrite something provably dead, and nothing in
  this boot-critical image can be proven dead.  The patch is therefore
  not implementable safely; the remaining source of the 0x922 input is
  the unanalyzed RX dispatch path.
- Full-flow run (init stage + handoff stop with D3hot re-arm + runtime +
  GT PHY DB + PHY_CFG): init reaches ALIVE and serves TX_ANT/PHY_CFG,
  the handoff completes and the runtime image uploads, but the runtime
  CPU still never signals ALIVE.  Matches the documented warm-restart
  limitation; the D3hot cycle in the stop may be virtual (guest-side
  PMCSR readback only), so no real cold re-arm of the runtime CPU after
  the init image has run.
- Dispatcher search exhausted: 0x453c04 is not a literal, not a
  decoded immediate, and not `mlo + 0x3c04` (0x3c04 has no instruction
  reference either).  Combined with r38 being set only in unanalyzed
  code, the RX dispatch path is the unresolved remainder of FUN_11960's
  input chain.
- r38 has NO explicit writer in the init image: byte searches for the
  gas-verified encodings of `mov r38,rX` (0a26 ...), `lr r38,[aux]`
  (6a26 ...) find nothing, and the single `sr` use at 0x20bac reads it
  into an aux register.  Every use is a [r38] dereference.  Its value
  therefore comes from a mechanism not visible as an instruction
  (hardware/ABI), which closes the static search for the 0x922 input
  source.
- apm_init compared against iwlwifi once more: the OSC_CLK
  force-control sequence (trans-pcie.c:341) is inside the
  host_interrupt_operation_mode branch (7260/3160 only), so its absence
  in our transport is not a gap for the 8265.  The APMG clock enable,
  L1-active disable and RTC RFKILL clear are already implemented (ALIVE
  log: apmg ctrl=10a0000 en=2880004 dis=2880004 stt=0).  No host-side
  bring-up difference remains identified in that path.
- APMG lead closed: the 8265 config has apmg_not_supported = true
  (cfg-8000.c), so iwlwifi skips the APMG clock writes as our transport
  does - no gap there.
- SHARED_MEM_CFG before PHY_DB: the handshake works (smem addr=400000
  size=68000 page=421000 page_size=26000 rx=40e000 tx7=180 tx0=1c00),
  but the first PHY_DB command then gets no reply and the runtime error
  id becomes 0x2089.  So the shared-memory setup does not unlock PHY_DB;
  the uCode still stops serving.
- Data-driven test of the stream-shift idea: appending 8 zero bytes to
  the TX_ANT payload (12 instead of 4) makes the init uCode record error
  id 0x38 immediately after TX_ANT and PHY_CFG is no longer served - so
  the command framing is strictly length-validated and the 0x922 check
  only runs when PHY_CFG is processed.  The padding had a visible effect,
  confirming length coupling, but it asserts instead of shifting.
- Mask factors at the assert (from the globals dump): 0x80e568 =
  0x33020303 (PHY-SKU word read OK), 0x80e564 = 0.  The PHY-SKU high byte
  0x33 selects mask bits 16/17/20/21, so uVar6 = 0 must come from uVar3
  (entry r0 = 0x922) lacking those bits - the PHY-SKU side is not zero.
- Searching the GT 4G RAM dump for our PHY_CFG payload words
  {0x330018, 0x1b8e00db} finds nothing: the command DMA buffers are
  recycled by dump time (same as the PHY DB buffers).  A GT capture of
  live command buffers would have to be taken during the probe, not
  after it.
- UREG_UMAC_CURRENT_PC / LMAC1 / LMAC2 (0xa05c18/1c/20) read via
  HBUS_TARG_PRPH return 0x18489000 for all three (the stale
  CSR_HW_IF_CONFIG value) - these PC registers are not usable on this
  hardware, so a live uCode PC cannot be obtained this way.
- NVM_ACCESS with the long-group (group 1, wide header) framing that
  stock iwlwifi uses for 0x88 gives the same result as group 0: section
  12 read once, section 1 read fails, TX_ANT/PHY_CFG then unserved.  The
  one-request-per-boot behavior is independent of group, section, delay
  and target, so it is uCode-internal state, not request framing.
- Whole-DCCM scan for 0x922 after the stall finds exactly four: the
  exception context r17 slot (0x800d88), the error table (0x813a70), and
  two stack words (0x816eac, 0x816ebc).  Since the only 0x922 immediate
  in the image is the assert's LIMM and the DCCM init data has none,
  every occurrence originates from the assert path itself - the
  {0x922,3,0} stack pattern is the assert's own argument spill next to
  unrelated locals, NOT the 12-byte FIFO buffer.  The FIFO buffer is
  overwritten after the handler returns, so its source cannot be
  recovered post hoc.
- Command-budget probe (ECHO x6 right after runtime ALIVE): all six
  replies arrive, so there is NO global command budget - the queue keeps
  serving ordinary commands.
- PHY_DB isolated between ECHOs: PHY_DB type 1 replies, then an
  unsolicited cmd=2 group=0 len=24 frame arrives (likely REPLY_ERROR),
  and the following ECHOs get no reply at all.  So PHY_DB processing
  itself stops the command queue - even without a preceding TX_ANT and
  even in the standalone runtime.  That is the same stop seen after
  NVM_ACCESS and PHY_CFG: those handlers assert and the uCode stops
  serving afterwards.
- The cmd=2 group=0 len=24 error frame after PHY_DB carries
  {0, 0, 0, 0x5b958, 0, 0}.  0x5b958 is not within any mapped runtime
  section (the 0x0 code section is 0x50000 bytes), so it is not a code
  address and the frame does not name the failing site.  Reply logging
  now prints six payload words.
- GT memory tooling for a DCCM reference capture is verified: gtmem.img
  is the static ELF binary, and gtmem.c's protocol is GP_CNTRL at
  BAR0+0x24 (request bit 3, wait clock-ready bit 0 and not
  going-to-sleep bit 4), then read HBUS_TARG_MEM_RADDR 0x40c /
  RDAT 0x41c with hardware auto-increment.  It can be shipped on the
  existing extra virtio disk and used to capture GT's DCCM at
  0x80e540..0x80e580 for comparison with our post-stall values.
- GT register/DCCM capture via the console shell does not work: od/dd on
  /dev/mem at the 0x7000000000 BAR return EFAULT, while the compiled
  gtmem (mmap) worked in earlier sessions - the BAR needs mmap, which
  the shell tools cannot do.  The capture must ship the gtmem binary into
  GT on a virtio disk.
- GT memory capture now works with the gtmem binary on a virtio disk
  AND wlan0 brought up (MAC access is refused while the interface is
  down, returning the 0xa5a5a5a0 HBUS timeout sentinel).  GT's DCCM at
  0x80e540 in the runtime phase reads {00e3001e, 00b500be, 00e4001e,
  00b500be, ...} - a completely different phase from our init-stage
  values, so cross-phase comparison is not meaningful.
- Probe-time GT polling does not work: a background loop hammering
  gtmem MAC access while iwlwifi probes wedges modprobe (it never
  returns; Ctrl-C does not interrupt it).  The MAC-access handshake
  interferes with the init uCode's calibration, so the init-phase DCCM
  cannot be sampled this way.  GT was killed.
- FUN_11960 read at instruction level (delay slots included): the
  second lookup is NVM section 1 (not a leftover argument); the mask
  loop tests r17 against PHY-SKU bits 24-31, keeping bits 16-23; the
  exact condition is `mask = r17 & sel & 0x330000; assert iff
  (mask & 0x440000) != 0 || (mask & 0xf0000) == 0 || (mask & 0xf00000)
  == 0`.  With PHY-SKU 0x33020303, mask = r17 & 0x330000 - so if r17
  were our PHY_CFG payload word0 (0x330018) the check would PASS.
- Cross-check of section 1: the calibration read 0x80e570 = 0x7ffe and
  0x80e574 = 0x1000001, exactly GT's stock section-1 words 2 and 3 -
  the NVM path is working in the assert run.
- Filtering the 900 indirect control transfers for a nearby byte load
  (the command-id fetch a dispatcher must do) yields ZERO candidates, so
  the dispatcher is not identifiable among the linearly disassembled
  transfers either.  Together with the exhausted table/register/immediate
  searches, the RX dispatch path can only be recovered by a trace.
- Stream-shift experiments with a valid ECHO inserted between TX_ANT
  and PHY_CFG: shift 0 and shift 4 (empty ECHO) both give the 0x922
  assert with PHY_CFG served; shift 8 (ECHO with 4-byte payload) gives
  error 0x71 with PHY_CFG not served.  The 0x71 appears after the ECHO
  had already replied, so it may be an ECHO-handler assert on the
  4-byte payload rather than a stream shift - ambiguous.  A clean shift
  test would use two empty ECHOs.
- Clean stream-shift test: two empty ECHOs (8-byte shift, both replied)
  leave the 0x922 assert unchanged - so the 12-byte buffer is NOT a
  movable position in the command stream, and the earlier 0x71 was an
  ECHO-handler assert on the 4-byte payload.
- Full kernel test suite: only acpi_q35_power_reboot/shutdown fail, and
  they fail because their test ISOs were never built in this build
  directory (No such file or directory) - environmental, unrelated to
  the wifi changes.
- SF_CFG sent before PHY_DB (accepted, sent=1): ECHOs still all reply,
  but PHY_DB still stops the queue.  With SHARED_MEM_CFG, SF_CFG and
  TX_ANT all tested, every host command in iwlmvm's pre-PHY_DB order is
  covered, so the runtime's PHY_DB failure is caused by state the init
  stage produces, not by a missing host command.
- Deduction on the buffer value: 0x922 has exactly one source in the
  image (the assert LIMM at 0x11a90; the DCCM init data has none), so
  the 12-byte buffer could not have received 0x922 from our command
  payload.  Either it read stale stack content from an earlier assert
  spill or the TX-FIFO data register returned non-payload words.  In
  both cases the handler's read did not deliver the PHY_CFG payload,
  which explains why no host-side payload or stream-shift change ever
  moved the result.
- NVM rebuild order tests: rebuild (target 1) AFTER a read returns
  status 0x100; rebuild BEFORE any read returns status 0 but then the
  section-12 read fails.  So the rebuild path is destructive in this
  environment - it invalidates the boot-built cache (its OTP/NVM re-read
  does not reproduce the boot build).  Combined with the first-read-only
  behavior, this says any NVM handler activity beyond the first request
  poisons the cache, most simply because a successful read triggers a
  rebuild whose re-read fails.
- Firmware loader audit for a DMA race: load_section waits for each
  chunk's FH TX completion (wait_fh_tx) BEFORE setting that section's
  FH_UCODE_LOAD_STATUS bit, and the uCode gates its start on that status
  handshake; RELEASE_CPU_RESET before section loading matches iwlwifi's
  order.  So the CPU cannot read partially loaded sections - the
  boot-to-boot NVM variability is not explained by early CPU release.
- Calibration wait extended from 8 s to 60 s: INIT_COMPLETE still never
  arrives (a b1 CALIB_RES notification does arrive early in the boot,
  before the host PHY_CFG).  The calibration genuinely does not finish;
  it is not a slow-hardware timing issue.
- Interface-sequence replay (mvm_init_engine over the captured 42
  commands) on the standalone runtime: engine completed 0 steps - the
  first step timed out because the queue was already dead after TX_ANT
  and MCC_UPDATE (MCC replied with 224 bytes).  The run also read the
  card MAC from PRPH: f8:34:41:26:4a:58, identical to GT's base address.
  To be meaningful, the engine would have to run first, before
  TX_ANT/MCC.
- Interface-sequence engine run FIRST (before TX_ANT/MCC): TX_ANT and
  PHY_CFG are both served (PHY_CFG replies even without PHY DB), the
  paging step is skipped (needs the dynamic paging payload), and the next
  command times out - engine state 3, completed 2.  The command queue
  still stops after the PHY_CFG handling.
- Engine-first PHY_CFG error record: id 0x71 (same as every earlier
  runtime PHY_CFG wedge), record [4]=blink=0x24d90 (inside FUN_24cd8),
  [5]=0x3ad66 (halt loop), [6]=0x4a5ae (region not analyzable as code).
  So the runtime PHY_CFG handler asserts with 0x71 both standalone and
  in the engine order.
- Searching the runtime image for the immediate 0x71 gives ZERO hits in
  analyzed code: the PHY_CFG assert id is computed (or set in
  unanalyzed code), so the error record cannot name the failing check
  directly.  The runtime PHY_CFG thread is closed at the same limit as
  the init 0x922 thread.
- A/B test of making the mask check PASS: patching 0x11a5a
  `tst.ne r3,r17` -> `tst.ne r3,r2` (mask from PHY-SKU, which passes all
  assert conditions) prevents init ALIVE, reproduced 2/2, while the
  original firmware reaches ALIVE.  So the 0x922 assert/recovery path is
  integral to our boot; patching around the check is not a path forward.
  Original firmware restored (md5 98a43a12376830485336ae02d19fe575).
- XTAL check: SHR_APMG_XTAL_CFG (XTAL_ON_REQ) is only written in
  iwl_pcie_apm_lp_xtal_enable, which runs only when
  trans->cfg->lp_xtal_workaround is set - no 8000-family config sets it,
  so the 8265 flow has no XTAL-on step and our driver is not missing one.
- FUN_22c20 (called at the end of FUN_22d30) is the PHY DB notification
  sender: FUN_25898(header, 4, 0x80e554, 0x24, 0x6b, 1) sends the first
  section from the 0x80e554 workspace (the same area FUN_11960 uses),
  then FUN_25898(0x812ea0, 4), then per-channel-group 0x610-byte tables
  for groups 6..0.  The send path FUN_25898 -> FUN_25928 is the normal FH
  TX descriptor path (0xa00cc0 length/flags, header to the FIFO), and it
  calls FUN_26ee4 when TX space is insufficient - a possible blocking or
  error point for the calibration notifications.
- FUN_26ee4 decoded: it polls TX space (0xa00c34 - 0x20) and on timeout
  raises assert 0x22ce.  No 0x22ce appears in any run's error table, so
  the FH TX space never ran out during the PHY DB notification sends -
  the calibration stall is not TX-space exhaustion.  (The 0xa00c34 value
  remains a useful host-readable indicator for future runs.)
- FH TX space read after the stall: 0xa00c34 = 0x2000 (8192 bytes
  free), so the notification sender is not blocked by a full TX buffer.
  The uCode is simply not producing further notifications - the
  calibration stalls inside the uCode.
- FUN_12bbc (the 0x922 handler) is a power-management path, not just a
  logger: it writes APMG_PS_CTRL (0xa0300c) = 0x10000, executes
  `flag 0` at 0x12be4 (a trap instruction that CONTINUES at 0x12be8),
  writes 0xa0200c = 0x400, then builds the error record.  This explains
  why removing the 0x922 call breaks boot: the path is boot-critical.
  It also means 0x922 may be a NORMAL boot path (the recovery does
  needed power reconfiguration), so it is likely not the calibration
  stall cause.
- FUN_22d30's tail decoded: FUN_15540 copies PHY_CFG payload words
  1-2 into the PHY DB workspace 0x80e554/0x80e558 (the section FUN_22c20
  later sends); FUN_1e7c8 configures a channel and asserts 0x923 if
  FUN_1eb48 fails; FUN_15a4c is a large PHY/RF setup (writes 0xa74004,
  FUN_3f7c(1,0x100), two rounds of FUN_135ec / FUN_3fbc(500,0) with a
  0xa03c58 comparison that can assert via FUN_e518 with a LAB address).
  Since no PHY DB notification ever arrives after PHY_CFG, the stall is
  in one of these steps or in FUN_22c20 itself.
- Calibration-progress markers read from the host after the stall:
  0xa74004 bit 1 is NOT set (FUN_15a4c never ran) and 0x812af0 != 8
  (FUN_1e7c8 never reached its marker), while 0x80e554 = payload word 1
  proves FUN_15540 ran.  So the stall is inside FUN_15540's callees
  (FUN_1c338 -> FUN_1c66c, FUN_15314 -> FUN_f210) or FUN_1e7c8's
  prologue (FUN_1d680, FUN_1cf34, FUN_1cfc4, FUN_1d8d8).  FUN_1eb48 is a
  pure channel-range validator (0x41..0x5a) that returns 0 -> 0x923.
- Decompiling the six candidates: FUN_f210 (from FUN_15314) programs
  per-channel RF registers (FUN_26bd0(0x12/0x13,...)) by iterating the
  bits of 0x80e554 (the PHY DB cfg word) and finishes with FUN_157f8;
  FUN_1d680 (from FUN_1e7c8) compares DAT_0x80e560 with an auxreg
  constant and consults NVM section 3 via FUN_21790 with a 0x990 length
  test.  FUN_1cf34/0x1cfc4/0x1d8d8 decompile to plain call/return
  wrappers.  The remaining blocking candidates are the FUN_26bd0 RF
  programming path and FUN_157f8.
- FUN_26bd0 -> FUN_230a4 (plus a conditional 0xa01c84 write);
  FUN_157f8 reads tables through FUN_21104(0x20, buf, 0x118) and
  FUN_21104(0x23, buf, 800) with ROM defaults at 0x4540e8/0x454200 and
  stores them at 0x811568/0x811680.  FUN_21104 is the same ROM/OTP read
  helper used by the NVM build, so FUN_157f8 is another OTP-dependent
  path that can block.  Next: FUN_230a4 and FUN_21104.
- Correction: the 0x812af0 marker read shared its variable with the
  0x80e554 read in one log call, so unspecified argument evaluation
  order makes that value unreliable - "FUN_1e7c8 never reached its
  marker" is NOT verified.  Only 0xa74004 = 0x348 (bit 1 clear) is
  reliable: FUN_15a4c did not run.
- FUN_230a4 is a trivial table check and FUN_21104 is a bounded ROM
  table search (asserts 0xde0 on a length mismatch); neither is a
  blocking point.
- Clean markers (separate reads): 0x812af0 = 0 (ok) and 0xa74004 bit
  1 clear, while 0x80e554 = 0x1b8e00db.  FUN_15540 ran; FUN_1e7c8 did
  not reach its marker and FUN_15a4c did not run.  Stall window:
  FUN_15540's callees (FUN_1c338/FUN_15314) or FUN_1d6f0.
- Note: FUN_f210's loop count is the r1 half of FUN_e004()'s 64-bit
  return - a hardware-derived value - and each iteration programs RF
  registers through FUN_26bd0, so a large count or a hanging RF write is
  a plausible stall.
- FUN_e004 is a register-save thunk (st.aw r18/r17..., return), so
  FUN_f210's loop count is the 0xd passed by FUN_15314 - 13 bounded
  iterations, not an unbounded loop.  The stall is therefore inside one
  of those iterations (FUN_26bd0 RF programming) or in FUN_1d6f0.
- FUN_26bd0's body is trivial (FUN_230a4 table check, optional
  0xa01c84 write, return), so all 13 FUN_f210 iterations are cheap: no
  RF-write hang there.  The stall is in FUN_1c66c's or FUN_1d6f0's call
  trees.
- Marker run with FUN_1d680/FUN_1d6f0 flags: 0x812dc0 and 0x812ad8 read 0,
  but their read success flags were not logged and parts of DCCM are
  unreadable, so these zeros are unverified.  Verified-readable markers
  in the same run: 0x812af0 = 0 and 0x80e554 = 0x1b8e00db (FUN_15540
  ran, FUN_1d6f0 did not return).
- Verified marker reads (ok=1): 0x812dc0 = 0 and 0x812ad8 = 0, i.e.
  FUN_1d680's first store never ran.  Since FUN_15540 runs before
  FUN_1e7c8 in FUN_22d30, this may simply mean FUN_1e7c8 was never
  entered: the stall window is FUN_15540's callees (FUN_1c66c ->
  FUN_12b20 loop and the LAB_10a20 callback, or FUN_f210) or FUN_1e7c8's
  entry.
- The 0x1ca9c loop (entered from the reset path itself: 0xd0 bl
  0x20ba0 after the register clear and sp/gp/fp setup) is a
  self-interrupting IDLE loop: flag 6, sleep, flag 0, repeat, with
  interrupt handlers returning to ilink1 = 0x1cab2.  The stall state is
  the uCode idling while waiting for an event that never arrives -
  consistent with the calibration waiting on something the environment
  never provides.
- Vector 0x8 (0x5858) is the full exception entry: it saves r0-r11,
  mhi/mlo, lp_count and lp_start/end before dispatching, so the low
  vector entries route through the standard exception machinery that
  services the idle loop's interrupts.  The idle-loop interrupts are
  therefore real handler invocations, not a dead spin.

## Consolidated model (end of FUN_11960 / calibration investigation)

- Host-side bring-up, command framing, TFD/RX layout, firmware loading,
  APM/APMG, NVM request format and MAC identity all match stock iwlwifi
  on this card (verified against source and, where possible, GT).
- The init image reaches ALIVE, serves TX_ANT and PHY_CFG, and the
  calibration then never completes: the uCode idles in its reset-path
  idle loop (0x1ca9c, self-triggered interrupts 6/0) waiting for an
  event that never arrives.
- The 0x922 antenna-mask assert is driven by r17 = the first word of a
  12-byte buffer read from r38 in the PHY_CFG handler; r38 is set only in
  the unanalyzed RX dispatch path (no writer instruction exists in the
  image).  Skipping the assert prevents ALIVE, so the recovery path is
  boot-critical.
- The runtime image, cold-started standalone, reaches ALIVE and serves
  TX_ANT, but asserts (id 0x71) as soon as a PHY_DB command is processed;
  every host command iwlmvm sends before PHY_DB has been tested
  (SHARED_MEM_CFG, SF_CFG, TX_ANT, paging) without changing that.
- Both stages therefore depend on PHY state produced by a completed init
  calibration, and that calibration waits inside the uCode.
- What would unblock further work: a uCode execution trace, or a
  reproducible device reset that makes runs deterministic.  Neither is
  available in this environment.
- Completing the r38 writer search with load-family encodings: the five
  candidate 32-bit loads whose second word has low byte 0x26 decompile to
  functions with no in_r38 use at all - the 0x26 there is an offset
  field, not the destination.  So r38 truly has no writer in analyzed
  code; its value is set in the unanalyzed RX dispatch path.
- The 8265 advertises PCIe Function Level Reset (Device Capabilities
  0x10008ec0, bit 28) and FLR is now implemented in the driver
  (flr_reset: write Device Control bit 15, wait 200 ms, verify the
  platform cleared it).  Hardware run: "flr reset ctl=c10 complete=1".
  This is the first true device-level reset primitive.
- With FLR before bring-up, the NVM one-shot behavior is IDENTICAL (the
  first section read succeeds, all later requests return 0x100): it is
  deterministic uCode behavior, not persisted card state.
- NVM_ACCESS_COMPLETE (0x88 subcmd 0) sent between reads gets no reply
  and does not reset the handler either.
- Init stage after FLR: ALIVE, early b1 calibration notification,
  TX_ANT/PHY_CFG served, still no INIT_COMPLETE.
- The ALIVE payload's log_event_table (parsed but never used before) is
  readable: init ALIVE reports log=0x8038c8, and dumping 64 words after
  the stall shows entries with a DCCM pointer (0x8145cc) and a code
  address (0x1bf2c) in the first entries, then mostly zeros and a table
  of 0xd2xx values.  This is the uCode's own log - the first in-uCode
  visibility.  Next: decode entries with the firmware's log format
  strings.
- Log-area scan (0x8038c8..0x803cc8, nonzero words only): sparse content
  - word0 = 0x210, a DCCM pointer 0x8145cc at 0x1c, a code pointer
  0x1bf2c at 0x28, 9 at 0x48, 0xff at 0x8c - then from 0x114 a structured
  table with repeated 0x802130 and code addresses 0x10a20..0x10a2c,
  0x10808, 0x1bcc.  The referenced addresses hold code, not format
  strings, so without this firmware's log format the content cannot be
  decoded further.
- The global FUN_11980 publishes (0x805f18 = 0x80e560) has no static
  reader anywhere in the init image - only the write in FUN_11960.  The
  antenna workspace is consumed through a path not visible statically
  (computed pointer, other CPU image, or hardware).
- TX command path compared against iwlwifi's iwl_pcie_enqueue_hcmd (tx.c):
  wide header layout {cmd, group, seq16, len16, version, reserved} is
  identical, the sequence formula QUEUE_TO_SEQ|INDEX_TO_SEQ matches our
  tx.cpp exactly, and the command queue is 0 like ours.  iwlwifi splits
  the command into a first-TB buffer plus further TBs (extra/NОCOPY)
  while we use one contiguous TB, but the FH concatenates TBs in order,
  so the uCode's FIFO byte stream is identical either way.
- RX reclaim path compared against iwlwifi rx.c: the write pointer is
  FH_RSCSR_CHNL0_WPTR = round_down(write, 8) (ours matches, written
  redundantly), closed_rb_num is masked to 12 bits the same way, the RBD
  re-write on reuse stores the same DMA address (no-op for us), and the
  pre-ring MAC_SLEEP wake does not apply (GP_CNTRL going-to-sleep bit is
  clear after our stalls).  No host-visible RX difference remains.
- tx.cpp payload-slot bug (FOUND AND FIXED): the payload copy wrote
  _cmd_host[header_size + index] (always slot 0) instead of
  header[header_size + index] (the current TFD slot), so only slot 0
  ever carried its payload; every later command had a correct header and
  length but zero/stale payload.  This explains the whole record at once:
  the first NVM section succeeds and later reads behave like section 0,
  empty ECHOs work forever, PHY_CFG replies with a zero antenna mask
  (the 0x922 assert), and the runtime PHY_DB asserts right after the
  first command.  Covered now by intel8265_tx_unit/test_payload_lands_in_
  its_slot (red/green verified: it fails with the old line).
- Command slot enlarged from 256 to 4096 bytes: the largest host-command
  payload we send is the GT PHY DB TXP section (2056 + 4 + 8 header
  bytes), and send() silently refused anything above the old slot, which
  is why the runtime PHY DB replay only ever transmitted the 36-byte
  type-1 section.  The tx unit's fake DMA storage is now static (16 MB).
- MILESTONE: the payload-slot fix unblocks init calibration.  With the
  host NVM read skipped, TX_ANT and PHY_CFG are served, the antenna-mask
  check passes, and the init image sends the full PHY DB notification set
  (cmd 6b: CFG 36 bytes with 0x1b8e00d3 - exactly GT's captured d3 00 8e
  1b - then 8 TXP sections of 2056 and 7 PAPD sections of 1552 bytes)
  followed by INIT_COMPLETE (cmd 4).  "init wait complete=1".
- The module split also works on hardware: mod/wifi.km rc=0 and
  mod/intel8265.km rc=0 - inter-module linking resolves the 8265 driver's
  imports from the wifi module at boot.
- Remaining blocker: the runtime after handoff.  With the full stop and
  restart (dma=1 master=1, D3hot cycle) the runtime image uploads but
  never signals ALIVE.  Next: debug the runtime warm start now that init
  genuinely completes.
- Warm-start lead checked: our loader writes only FH_UCODE_LOAD_STATUS
  (0x1af0), while iwlwifi's 8000 path also writes UREG_UCODE_LOAD_STATUS
  (0xa05c40, "cleared after MAC reset").  A literal 0xa05c40 does not
  appear in either the init or the runtime image, so the uCode does not
  reference it directly - the lead is weak unless it is reached via
  mlo+offset.
- WARM-START FIXED: the hand-off start never re-applied SCD_GP_CTRL
  (AUTO_ACTIVE | ENABLE_31Q) after the stop's D3hot cycle, which resets
  the SCD block.  Re-applying it exactly like the cold startup makes the
  runtime reach ALIVE after a completed init (runtime alive status=cafe,
  dram=1f8040).  Working combination: run_init_stage=true,
  read_init_nvm=false, run_handoff_stop=true.
- With the runtime ALIVE, the GT PHY DB replay is accepted for the CFG,
  CALIB_NCH and all 7 PAPD sections and the first 2 TXP sections; the
  third TXP (group 5) gets no reply, the runtime records error 0x2b12,
  and PHY_CFG after it is unserved.  Next: why the TXP processing stops.
- Runtime PHY_DB handler (0x36140, table entry for 0x6c) decoded:
  CFG reads 36 bytes to 0x80b844; CALIB_NCH 4 bytes; PAPD reads
  0x610/0x564 bytes into a buffer from FUN_2b5b8; TXP takes `space` from
  the first word, stores into a strided table at 0x80d098 + (7-space)*0x200
  (space 0 is truncated to 0x4cc bytes, others 0x800), runs FUN_25994 per
  section, and calls FUN_4621c when space == 7.  The space=0 write range
  0x80e098..0x80e563 overlaps the 0x80e554 workspace.  Error id 0x2b12 is
  computed (no immediate), and the record again shows ilink1 = 0x3ad66
  (halt loop), so it is opaque.  Next variants: reverse TXP order, skip
  TXP groups >= 2, and feed the runtime OUR init's notifications
  (requires raising the 6-section stash cap and copying the data).
- Following the runtime PHY DB programming chain: FUN_25994 ->
  FUN_23348 (FUN_479d8/47a5c/47b08) and FUN_2336c, which copies 8 words
  per entry into a hardware table at 0xa35600 + index*0x20.  A faulting
  write there would produce exactly the opaque exception we see on TXP
  group 2.  Next: check whether 0xa35600 is readable/writable from the
  host after the stall and which index group 2 uses.
- Live PHY DB replay works: collecting our own init's 17 notifications
  (owned 64 KiB collector, phy_db_section_max raised to 24) and replaying
  them ascending by type/space on the runtime gives "live phy db
  sections=17 sent=17", MCC replies, and an all-zero runtime error table.
  The earlier TXP mismatch was indeed GT-vs-this-boot validation data.
- PHY_CFG after the live replay still asserts with id 0x71 (same opaque
  record).  All nine PHY_CFG callbacks were created and decompiled: none
  references the assert path directly, so 0x71 comes from their callees.
- PHY_CFG FIXED: the runtime (REGULAR) image needs its own default
  calibration tuple {phy_cfg=0x330018, flow=0x088e10db, event=0x0b02909b}
  (from the firmware's DEF_CALIB TLV index 0), not the INIT tuple
  {0x1b8e00db, 0}.  With that tuple AND proactive FW_PAGING_BLOCK after
  RT ALIVE, the complete runtime start is clean: ALIVE, paging, SMEM,
  SF, TX_ANT, live PHY DB (17/17), PHY_CFG, MCC - post-phy error table
  all zeros, radio published.  (The two changes were made together; the
  tuple alone is the leading candidate since paging had replied cleanly.)
- Interface-sequence engine on the now-clean runtime: 2 steps complete
  (previously 0), then FW_PAGING_BLOCK is skipped (needs the dynamic
  paging payload) and the next step times out (engine state 3).  Next:
  teach the engine to send the real paging block, then identify the
  following command that times out.
- Engine owning the whole sequence does not work: its captured order sends
  FW_PAGING_BLOCK too late (after TX_ANT/PHY_CFG), and the runtime ignores
  it (no reply), then SHARED_MEM_CFG duplicates also time out.  The manual
  startup (proactive paging right after ALIVE, then SMEM/SF/TX_ANT/live
  PHY DB/PHY_CFG) remains the working configuration; the engine should
  only replay the interface part after it.
- Engine interface replay after the working startup: 10-12 steps complete
  (TX_ANT, PHY_CFG, paging, SMEM, SF, MCC, LEDs, ...), then MAC_CONTEXT
  (cmd 0x28, group 1) gets no reply.  The payload fields (id_and_color,
  mac_type, filter flags, rates) must match what the FW validates; the
  next step is to derive them exactly from iwlwifi's mac-ctxt.c.
- MAC_CONTEXT (0x28, group 1) with mac_type=FW_MAC_TYPE_BSS_STA(5),
  filter_flags=0x44 (ACCEPT_GRP|IN_BEACON), id 0, tsf 0, GT MAC address,
  broadcast bssid: still no reply from the runtime.  The 10 preceding
  interface steps all replied (PHY_DB, PHY_CFG, MCC, 0x9b, 0x1d, 0x18,
  0x4/0x4, 0x3/0x4, 0xee, 0x77, 0xc, 0x48 x2).  Rather than guess one
  field per hardware run, re-capture GT's exact MAC_CONTEXT payload (the
  raw trace page was lost with the host restart) - that also yields every
  other dynamic payload at once.
- MAC_CONTEXT ACCEPTED: GT's exact captured payloads (embedded as
  mac_ctx_captures: ADD, ADD, MODIFY with EDCA parameters) get replies
  from the runtime, and the engine completes the interface sequence
  (state=2, completed=15).  Guessed fields were wrong in several places
  (action=1 for the first contexts, bssid all zero, cck/ofdm rates
  0x0f/0x15, per-AC cw_min 1/2/4/8) - the capture settled them.
- The GT hcmd trace re-capture (43 commands with full payloads) is the
  authoritative source for every dynamic interface payload; the raw page
  is in /tmp/gt-console.log on tymkgurl until the next cleanup.
- Full interface-sequence run ends clean: post-engine error table all
  zero, MAC f8:34:41:26:4a:58, radio published.  The whole captured
  iwlwifi startup + interface sequence now executes on the 8265 from
  Astia.  Next phase is the data path (real TX/RX frames, association,
  keys, wpad glue).
- Data-path assessment: radio (the wifi::device implementation) still
  stubs scan/scan_results/connect/disconnect/connected.  The firmware
  side is now ready for them (full startup + interface sequence run
  clean), so these are the next implementation targets: scan via the
  mvm scan command and its notifications, then association and keys,
  then TX/RX data frames.
- Scan: built a static nl80211 scan trigger, shipped it to GT on a vfat
  disk, and captured stock iwlwifi's scan host command: cmd 0x0d group
  1, wide header, 1684-byte payload (scan_gt.hpp).  Sent from Astia after
  the completed interface sequence: the command is queued but produces
  no notifications in 10 s, and the runtime error record shows id 0x71
  (opaque; same r0 as the earlier PHY_CFG failure).  Next: identify which
  scan fields the runtime validates (possibly a token/uid or channel
  indices tied to its own state).
- Correction on the scan capture: 0x0d maps to the runtime table's
  DEFAULT handler (167 of 256 entries share 0x37580), so the captured
  0x0d command was not the scan proper.  The runtime has real handlers
  for 0x50 (0x3556c, the legacy SCAN_REQUEST id) and 0x6c etc.
  Next: capture GT's 0x50 command (or find which id its scan really
  used) - the scan trigger did not produce a 0x50 record, so its netlink
  ACK may not mean the FW scan ran.
- The runtime's shared table handler 0x37580 is the ERROR handler: it
  calls FUN_18e2c(0x38, cmd_index, ...) - the source of every 0x38 record
  (unsupported command id).  SCAN_REQ_UMAC (0x0d, per iwlwifi
  commands.h) maps to it in this runtime image, so the GT scan request
  may not have succeeded either (never verified).  Next: verify GT scan
  results; if absent, use the LMAC scan path (SCAN_OFFLOAD_REQUEST_CMD
  0x51) instead.
- GT dmesg after the scan trigger shows no scan errors, but no scan
  activity either - scan success in GT is still unverified (there is no
  supplicant in the GT image and scans were never checked before).  With
  the runtime mapping SCAN_REQ_UMAC to the error handler, the UMAC scan
  path looks unsupported on this runtime image.
- Two viable routes for the driver's scan(): (a) verify/!use the LMAC
  scan (SCAN_OFFLOAD_REQUEST_CMD 0x51, handler 0x3556c) with
  iwl_scan_req_lmac payloads; (b) implement the scan in the driver by
  tuning the PHY context per channel and collecting beacons from the RX
  data path - no FW scan command at all.
- PHY_CONTEXT now works: the runtime's context action enum is
  1 = ADD, 2 = MODIFY, 3 = REMOVE (not the newer 0/1/2), and the payload is
  the 36-byte v1 layout.  With action=1 the command is answered
  (mvm rx cmd=8) and the error table stays zero.
- No RX frames arrive in the following drain: the STA MAC context filters
  (ACCEPT_GRP | IN_BEACON) do not pass foreign beacons unless the MAC is
  associated or promiscuous, so scan results need either an RX filter
  change (IN_PROMISC) or a working FW scan command.
- Widening the final MAC_CONTEXT filter to 0x46 (adding
  MAC_FILTER_IN_CONTROL_AND_MGMT) still produces no RX frames after the
  PHY context is set (error table stays zero).  Possible causes: the
  filter field is not what limits RX, the RX data path needs more setup,
  or there are simply no beacons in this RF environment - unverified,
  since GT never had a supplicant and scan results were never checked.
  Next: verify from GT whether any beacons exist here (dump scan
  results), then decide between monitor-mode RX and the FW scan command.
- GT scan verified working in this environment: the extended scan tool
  dumped 50+ BSS entries with real SSIDs, so APs abound.
- Sending the captured SCAN_REQ_UMAC after a working interface sequence
  and PHY context still yields no RX frames, and the opaque 0x71 record
  appears.  Since SCAN_REQ_UMAC is an async command (no reply expected),
  the absence of scan notifications means the FW did not scan or its
  results are filtered.  Next hypotheses: the scan payload's channel
  list/token must match FW state, the RX filter must pass probe
  responses, or the RX data path needs its own queue setup.
- scan.h fetched: struct iwl_scan_req_umac starts {flags, uid, ooc_priority,
  general_flags16, ...}.  GT's captured scan request has uid = 0 (its
  first scan), so uid continuity is not what blocks ours.
- Dispatch insight: the 8265 runs two CPUs (LMAC + UMAC).  The table
  analyzed at 0x452c4c lives in the CPU1/LMAC image and maps 0x0d to the
  error handler, yet GT's scan works - so SCAN_REQ_UMAC is most likely
  dispatched by the UMAC (CPU2) image, which has its own table.  Next:
  locate the UMAC command table and handler for 0x0d.
- UMAC dispatch search: the runtime image maps to two CPUs (code at
  0x0 and 0x410000 of 0x7190 bytes, DCCM2 at 0x80458000), but NO run of
  pointers into the CPU2 code range exists in any runtime section (best
  run = 1).  The UMAC command dispatch is therefore not a simple handler
  table like the LMAC one; locating it needs a different approach (e.g.
  a GT trace of the UMAC command path or Ghidra analysis of 0x410000).
- Ghidra runtime project audit: the UMAC (CPU2) code section at
  0x410000 is NOT mapped in ghidra-proj-rt, and the extracted rt_*.bin
  set does not match the current firmware's section list (0x448000 is
  0xf4b0 in the firmware but 0xc84c in the extracted file) - the runtime
  analysis project was built from a stale extraction.  Any UMAC analysis
  needs a fresh extraction of the runtime sections and a re-import before
  it can be trusted.
- Scan discriminators run: the scan TFD is consumed by the uCode
  (SCD rd == wr after the drain), so 0x0d IS dispatched; re-sending the
  captured SCAN_CFG (0x0c) right before it is accepted (reply) and still
  produces no scan notifications, only the opaque 0x71 halt record.
  So neither the request payload, the SCAN_CFG state, the PHY context
  nor the MAC contexts are the missing piece; the next step is the
  triage's rank 2 - a fresh GT capture of the complete scan transaction
  including RX notifications, compared byte-for-byte at the TFD.
- GT full-scan capture attempt (rank 2) did not complete: the trace
  pages came back empty and the GT console shell then wedged (commands
  echo, no output).  GT was killed.  The verified state from the earlier
  discriminators stands; a fresh GT capture needs a clean boot and a
  simpler staged script.
- GT full-scan capture (rank 2) still incomplete after several attempts:
  console batches wedge the shell, the full trace is too large to cat,
  and the disk-writeback variant produced no files (the staged script
  did not reach its copy step).  No new GT data this round; the earlier
  verified discriminators stand.  A reliable channel (e.g. a writable
  tool disk plus a script that is verified to run) is a prerequisite.
- GT working-scan RX signature captured with the text trace: after
  hcmd 0x01.0x0d the FW sends RX 0x10d, then RX 0xc0 (RX PHY) / 0xc1
  (RX MPDU) pairs for every received frame - 148 events for one scan.
  Astia produces none of them, so the comparison target for our scan is:
  RX 0x10d first, then 0xc0/0xc1 pairs.
- Scan early-record probe: 50 ms after the scan TFD is sent, the error
  record already reads id 0x71 with ilink1 = 0x3ad66 (halt loop) - the
  failure is immediate, so the record cannot be dismissed as a later
  overwrite.  The vector-table gap at 0x20/0x24 turned out to be
  flag 0 / flag 1 stubs (same 0x2069 encoding as 0x28/0x2c), not a
  hidden halt entry.
- IMPORTANT structural correction from a full TLV map of the .ucode:
  the INIT image is TLV type 20 (13 sections, including the UMAC/CPU2
  code at 0x410000, size 0x7194) while the RUNTIME image is type 19
  (12 sections, NO 0x410000).  So the UMAC code belongs to the INIT
  image and keeps running across the init->runtime transition; the
  ghidra-proj-rt project (built from the runtime set) has no UMAC and
  any UMAC analysis must use the init project (ghidra-proj).
- UMAC entry: 0x410000 b 0x412080; 0x412080 is a small init sequence
  (calls 0x411af4, 0x41216c, 0x4113c0) then returns.
- The scan RX id 0x10d is not a literal immediate in the init image, so
  it is constructed at runtime (e.g. cmd | 0x100).

## Current picture (verified end to end in one boot, 2026-12-23)

Working pipeline on the real 8265, all with zero firmware error tables:
FLR reset; init firmware reaches ALIVE and completes calibration
(INIT_COMPLETE); runtime ALIVE after hand-off (SCD_GP_CTRL re-applied);
live PHY DB replay (17/17 from our own init); PHY_CFG with the REGULAR
calibration tuple; the captured interface sequence (15 steps, including
three MAC_CONTEXT commands with captured payloads); PHY_CONTEXT on a
channel.

Long-standing mystery solved: tx.cpp wrote every command's payload to
TFD slot 0, so all commands after the first carried a correct header
with zero/stale payload - that explained the NVM one-shot behavior, the
0x922 antenna-mask assert, the PHY_DB asserts and the runtime PHY_CFG
wedge.

Open: the UMAC scan request (0x0d) is consumed but yields no RX frames
(GT reference: RX 0x10d, then RX 0xc0/0xc1 pairs per frame). The UMAC
code lives in the INIT image at 0x410000 (the runtime set has no CPU2
image), and 0x10d is constructed at runtime, not a literal.
- UMAC dispatch hunt: 276 indirect control transfers exist in the UMAC
  code (0x410000-0x418000), too many to classify blindly, and NO UMAC
  code references the LMAC command-FIFO item count (0xa00438) - the UMAC
  has its own command path.  Continuing this needs a UMAC-specific entry
  point (its RX/command handler), which is an open-ended RE task.
- RX filter extreme: with the final MAC_CONTEXT filter set to
  0xffffffff (pass everything), still no RX frames arrive after the PHY
  context.  The filter is not the limiter - next suspect is the channel
  info itself (the PHY table entry stored at 0x44dce4+ in FW SRAM can be
  read back from the host to confirm the channel), or the RX data path.
- PHY table readback after PHY_CONTEXT: the firmware stores band 1 /
  channel 6 (0x601), rxchain 0x2806, txchain 3 - the channel really is
  configured.
- BINDING_CONTEXT (0x2b) sent as struct iwl_binding_cmd {id=0, action=1,
  macs={0,-1,-1}, phy=0, lmac_id=0}: accepted (reply), but the following
  RX drain still yields no frames.  MAC + PHY + binding contexts are all
  in place; RX delivery needs something else (or the RF path is not
  enabled).
- GT control experiment: with wlan0 up but idle (no scan), stock
  iwlwifi receives ZERO frames (RX trace count 0 over 4 s).  Our driver's
  idle behavior is therefore normal, and the FW scan command is the only
  RX path - fixing its dispatch is required for any receive capability.
- Searching the INIT image's 0x448000 data section (0xf4b0 bytes) for
  pointer runs into the UMAC code range also finds none.  The UMAC
  dispatch is not a plain u32 pointer table in any loaded section, so
  locating it requires full UMAC code analysis from its entry point -
  a dedicated effort beyond incremental steps.
- UMAC analysis unblocked: the 0x410000 block was mapped exec=false in the
  Ghidra init project.  Marked executable (SetExec8265) and re-analyzed
  (analysis succeeded), so the UMAC code now disassembles.  Its vector
  table at 0x410000 decodes: reset b 0x412080, plus exception vectors
  jumping into shared low-image handlers (0x8030, 0xd4e4, 0xd2c4,
  0xd35c, 0xd3dc).  No direct reference to the CPU2 command FIFO
  (0xa00538) - likely accessed base+offset.
- UMAC entry decoded after the exec fix: FUN_412080 calls
  FUN_411af4(1,1), FUN_41216c(&LAB_41209c), FUN_4113c0(1).
  LAB_41209c in turn drives several UMAC subsystems (0x415238,
  0x415788, 0x415954, 0x411af4).  This is the UMAC init flow; the command
  dispatch is downstream and still to be located.
- The 0x71 record id is explained: FUN_7f2c raises FUN_e4ec(0x1071)
  when DAT_0x800af1 bit 2 is set during a PHY/AUX register processing
  path (0xa604xx).  The record masks the 0x1000 flag, showing 0x71.
  This is a real FW error site (found via FindImm 0x71 on the fully
  analyzed init image, which only became possible after the UMAC block
  was made executable).
- All writes to 0x800af1 are inside FUN_7f2c itself: the 0x1071 error is
  decided from the 0xa604xx hardware register values that function
  processes (a PHY/AUX response it deems invalid), not from external
  state.  Whether the scan path reaches it is still open; the record's
  0x71 is consistent with this error family.
- FUN_7f2c is called from FUN_16d4 (twice): unconditionally in its
  processing loop and again when in_r32 & 0x200000.  FUN_16d4 reads the
  command FIFO count, so the 0x1071 PHY-register validation error can
  fire from normal command-path processing when the 0xa604xx register
  values look invalid.
- Scan payload bug fixed: the captured hcmd array (which already contains
  GT's 8-byte wide header) was replayed as the payload, shifting the whole
  iwl_scan_req_umac struct by 8 bytes.  Sending request+8 (1684 bytes)
  makes the scan command proceed without any error record (post-scan
  table all zero).
- Still no RX frames during the drain.  With PHY context + binding active,
  the 0x71 PHY-validation record returns, so the binding/channel state
  changes the scan path.  Next: separate the binding from the PHY context
  to see which one triggers the PHY validation error.
- Separation result: PHY context WITHOUT binding -> scan clean (no
  record) but no RX.  With the binding the 0x71 PHY-validation error
  returns.  So the binding activates the MAC/PHY processing that then
  rejects the current PHY register state (0xa604xx), while without it the
  scan is accepted but nothing is received.
- af1's bit 2 cannot come from FUN_7f2c's own byte assignments (0/2/1/0
  only); the 0x800af0 state word is also written by FUN_6830 (0x68e6,
  0x6918) and FUN_5670 (0x5692, 0x584e) at word granularity.  Those are
  the next functions to inspect for the source of the 0x1071 condition.
- FUN_6830/FUN_5670 write only the af0 BYTE (channel/config values), not
  af1.  No writer of af1 bit 2 was found, so the FUN_7f2c 0x1071 branch may
  be unreachable - meaning the record's 0x71 is more likely just a
  leftover r0 captured after the halt loop's own interrupts, and the
  0x1071 attribution is not established.
- The binding alone (no scan, no handoff stop in this run) produces the
  0x71 record: BINDING_CONTEXT's activation calls (FUN_4475c, FUN_46300,
  FUN_445e8, FUN_3e878, FUN_192e0, FUN_446e4) reject the current PHY
  state.  The scan is not involved.  Next: the activation call that
  raises the error.
- FUN_3e878(...,1) -> FUN_1f2b8 is a trivial store of the MAC/PHY mask;
  FUN_44a24(phy) checks the PHY table entry byte at 0x44dd20 + phy*0x40
  == 1, and our readback shows 0x01 there, so FUN_445e8's 0x90e check
  passes.  The binding activation error is further down; the descent
  continues through the remaining activation calls.
- GT's captured ifup sequence contains NEITHER PHY_CONTEXT nor
  BINDING_CONTEXT - both were our speculative additions.  GT's scan is
  just SCAN_REQ_UMAC (0x0d) on top of the ifup sequence, which our
  no-binding run now matches exactly (payload corrected) and is accepted
  silently.  Host-visible scan inputs are therefore complete and correct;
  the remaining gap is UMAC-internal scan execution.
- UMAC hardware access is base+offset (no direct references to
  0xa00cc0 either), so reference-based searches cannot find its send or
  command paths.  UMAC RE must proceed from its entry functions instead.
- UMAC entry setup decoded: FUN_41216c registers LAB_41209c with
  FUN_411f2c(1,0,0xe1,...), FUN_415954(0,0) and FUN_41590c(0,0,cb);
  FUN_411af4 reads FUN_410138() (a CPU/hardware id) and errors when it is
  >2 or != 2.  The command/RX dispatch is still further in the UMAC.
- The UMAC vector at 0x41001c jumps to 0x8030, which is FH interrupt
  handling code in the low image (writes 0xa04714, calls 0x4f38).  So
  UMAC interrupt dispatch shares the common FH path; the UMAC-specific
  command handling hangs off it further down.
- 0x4f38 (called from the shared FH interrupt handler) is an FH config
  helper (0xa02554 = 0, 0xa02410 = 0x7fff, 0xa0241c = 0x1b,
  0xa0242c = 0), not the command dispatch.
- Resume point / hypothesis for the scan dispatch: the host-command path
  is probably shared - one dispatcher in the common low-image code reads
  the FH TX FIFO and routes by command id, with the LMAC table (0x452c4c)
  serving CPU1 and UMAC-owned ids (SCAN_REQ_UMAC 0x0d) forwarded to CPU2
  through a mailbox/shared-memory handoff.  Evidence: the UMAC never
  references the FIFO registers directly, its hardware access is
  base+offset, and the LMAC table's 0x0d entry is irrelevant to GT's
  working scan.  Next: find the CPU-to-CPU mailbox (possibly in the small
  0x440000/0x404000/0x405000 sections) and the routing decision.
- The small CPU2-related sections are image headers, not mailboxes:
  0x404000/0x405000/0x440000 each start {6, 0xa1, 0x10000, 0x8086,
  0x20250526, <word>, 0x40, 0x40, 1, 0xc8e8e144, ...} - a header with the
  firmware build id 0xc8e8e144 and one differing word at offset 0x18
  (0x1fa42, 0x9ad9, 0x9ca6).  The CPU-to-CPU mailbox is elsewhere.
- Memory-model correction: the UMAC sets sp = 0x800f6c and gp = 0x800220,
  i.e. CPU1 and CPU2 SHARE the 0x800000 DCCM (UMAC in the low area, LMAC
  stack around 0x816xxx).  The 0x80458000 section is therefore not
  DCCM2.  The CPU-to-CPU handoff should live in this shared DCCM, which
  the host can read - a practical probe for the mailbox.
- Shared-DCCM intersection (new script ScanSharedDccm8265): the UMAC
  references 172 DCCM addresses, the LMAC 1689, and 11 are shared by both:
  0x800000, 0x800004, 0x800006, 0x800010, 0x80002c, 0x800030, 0x800044
  (a low handshake block), 0x803574, 0x8038c8 (the log table), 0x813a6c
  (the error table) and 0x817080 (the SCD base).  The low block is the
  prime CPU-to-CPU mailbox candidate.
- Handshake block accessors enumerated. LMAC side: FUN_13bd8 (writes
  0x800000/0x800010), FUN_4cdc, FUN_7f2c, FUN_824, FUN_49d4, FUN_255b4,
  FUN_1f6b8.  UMAC side: FUN_4105d4 (writes 0x800000), FUN_4115d8 (reads
  0x800010, 0x80002c), FUN_414998/FUN_4149d8 (read 0x800004),
  FUN_414aa8, FUN_414bcc, FUN_414bf4 (writes 0x800004/0x800006).  These
  pairs are the concrete CPU-to-CPU sync code - the next decompile
  targets for the command handoff.
- FUN_4105d4 (UMAC) is exception/interrupt-context code: it stores a
  stack pointer into 0x800000, touches the 0xde0000 AUX register and FH
  registers (0xa445d8/0xa445f8/0xa447b0).  The low shared block is
  therefore exception/interrupt bookkeeping shared between CPUs, not
  obviously a command mailbox.  The mailbox, if any, is elsewhere.
- RX diagnostics around the scan drain: closed index stays at 41 for the
  whole 10 s and the only rx event is "empty" - the firmware delivers
  nothing during the scan.  No hidden frames or RX bookkeeping bug; the
  scan really does not run in the FW.
- Confirmed from Linux v6.12 pcie/tx.c: iwl_pcie_enqueue_hcmd does NOT
  program the SCD byte-count table (Astia does write a rounded length
  there), and it builds the TFD as TB0 = dedicated first-TB buffer
  (64-byte stride, up to IWL_FIRST_TB_SIZE = 20 bytes), TB1 = remaining
  copied bytes, TB2+ = NOCOPY/DUP fragments.  Astia sends one contiguous
  TB.  These are the two concrete transport differences left to A/B.
- A/B of byte-count programming: with the BC entry disabled (matching
  iwlwifi's hcmd enqueue), the scan run produced the 0x71 record where the
  BC-on run with the same contexts was clean - so in our SCD
  configuration the BC entry IS required.  Reverted to programming it.
  The remaining transport difference is the TB0/TB1 split.
- TB-split feasibility: dma.hpp supports 8 regions (0-5 used), so a
  first-TB region fits.  However our working TFD writes num_tbs at byte 3
  with TB0 at bytes 4-9, while iwlwifi's packed struct has num_tbs at
  byte 0 and TB0 at 1-6.  Since our layout demonstrably works, the FH TFD
  format here differs from iwlwifi's struct and the TB1 offset (byte 10
  vs 12) cannot be assumed - the split needs the real layout confirmed
  first.  Also note the byte stream the uCode reads is identical either
  way, so the split is unlikely to change scan behavior.
- GT DCCM before/during/after scan captured with gtmem (3 x 8 KiB at
  0x800000, written back through the tool disk) and diffed: 120 words
  change during the scan.  Notable scan-state candidates:
  0x800af0 = 0x000a0044 (af0 byte = 0x44, the value FUN_7f2c processes),
  0x800af4/af8/afc/0b00, 0x800b34-0x800b3c, 0x800c34, and the 0x800c5c
  block (0xffffffff/0xffff/deadbeef fields).  These are the cross-
  reference targets for locating the scan state machine in the code.
- Cross-referencing the changed DCCM words (0x800c34, 0x800b34,
  0x800c5c) finds no direct references in the init image - they are
  reached through base+offset pointers, so the Ghidra reference path
  cannot find their writers.  Caveat: without a no-scan control diff some
  of the 120 changed words may be ordinary timer/statistics churn; a
  control capture would filter them.
- Control capture (identical timing, no scan) changes only 6 DCCM words,
  so 114 of the 120 words in the scan diff are genuinely scan-specific.
  The map is validated: 0x800af0 (af0 = 0x44), 0x800af4-0x800b00,
  0x800b34-0x800b3c, 0x800c34, the 0x800c5c block, 0x8009ac/0x8009b4/
  0x8009b8, 0x800a0c and others.  Remaining problem: their writers use
  base+offset addressing that Ghidra reference search cannot follow.
- Contents of the changed DCCM regions (during scan) resemble a
  hardware/diagnostics snapshot (0x200c4018, repeated 0xa28a1998,
  0xffffffff/deadbeef markers, 0x1001) rather than a scan config, so the
  structures can only be named by identifying their writers.
- No instruction carries the 0xa14 offset (0x800c34 - gp), so the
  scan-state fields are reached through runtime-loaded pointers.  All
  static search routes (references, immediates, pointer tables) are now
  exhausted for the UMAC scan work; the next step needs manual dataflow
  analysis inside the UMAC code.
- FUN_25d84 (computes the 0x800af0 byte) is a hash-table lookup:
  hash of (DAT_0x800a34, DAT_0x800a38) indexes a chain at 0x813564,
  compares keys, returns a descriptor byte (0x80 when absent).  So
  af0 = 0x44 during GT's scan is a looked-up descriptor, not a raw
  channel number.
- FUN_5670 is the channel-selection state machine: it looks up the
  descriptor from (0x800a34, 0x800a38), maps it through FUN_46c0 to a
  channel index (0x800ac4), validates against the valid-channel mask
  (0x805b78), and asserts 0x1011 / 0x100d when no usable channel is
  found.  af0/ac4 are the current channel descriptor/index.
- Scan-state comparison (one run): our runtime after the scan has
  0x800af0 = 0, 0x800ac4 = 0 and the valid-channel mask 0x805b78 =
  0x3c50388 (channels ARE available), while GT during its scan has
  0x800af0 = 0x44.  So the scan's channel-selection machinery never ran
  in ours; the request is consumed but the scan state machine is never
  entered (and the opaque 0x71 record appears).
- The two `cmp r1,0x100` sites in the UMAC are table-clearing loops
  (FUN_411848 clears 256 words; FUN_412ac0 clears 1 KiB via
  FUN_412de4) - not command dispatchers.
- Caller chain established: FUN_5670 (channel selection) <- FUN_9658
  (channel tuning, reads PHY regs 0xa02478/0xa0247c) <- FUN_8de4 <- the
  UMAC's FUN_4105d4 (state 7).  So the UMAC orchestrates the channel
  work by running shared low-image code - a real cross-CPU structure.
- UMAC message loop located: FUN_415884 fetches messages via
  FUN_415260(0,&msg) and dispatches through a per-type table
  (r15 = PCL literal at 0x415a88; entries are {data, handler} with the
  handler at +4, asserted non-null via FUN_411838(9,0x1b,...)), and
  message type 10 runs FUN_411a08 (channel switch).  The literal
  decodes to 0xd60080 (or 0xf0bc with byte-scaled offsets) - neither is
  a coherent table base in a loaded section, so the exact table address
  is still ambiguous.  The high-level dispatch structure is established:
  type -> per-type table -> indexed handler.
- The message-loop table base literal is 0xd60080, which lies outside
  every loaded firmware section (no plausible pointer exists in the
  surrounding constant pool either).  That is consistent with the message
  tables living in a hardware/shared IPC block rather than uCode RAM -
  i.e. 0xd60080 may be the inter-CPU mailbox window.
- The message-loop literal is definitively 0xd60080: the instruction at
  0x41588a is gas-verified ld_s r15,[pcl,0x80] (word-scaled), and the
  word at 0x415a88 holds 0xd60080.  0xd60080 matches no loaded firmware
  section and no other instruction references 0xd6xxxx - its address
  space is unknown (possibly a runtime-allocated DRAM area or a hardware
  block reachable only at run time).
- Our DMA regions: tfd=0x7e008000, cmd=0x7e200000, bc=0x7e010000,
  rbd=0x7e067000, bufs=0x7e100000, status=0x7e0a7000.  The message-loop
  table base 0xd60080 is not inside any of them, so it must be a
  FIRMWARE-SPACE address that maps to host DRAM through a window the
  driver configures (the SMEM config is such a window: FW addr 0x400000).
  Next: identify the window covering 0xd6xxxx.
- The 0xd6xxxx block is referenced by ten UMAC literals (0xd60040,
  0xd60080, 0xd60100, 0xd60140/44/4c) - a real IPC/shared block - but
  host reads through the MAC window return the 0xbadacce1 bad-access
  sentinel, so it is not reachable from the host side.
- FUN_415260 (message fetch) decoded: a queue pop from 0x14-stride
  control blocks (ring base, read pointer, entry width at +4, count at
  +0x12).  Empty queue returns 10 (FUN_415884 then runs the channel switch
  request); otherwise it wraps the read pointer, copies the message words
  and decrements the count, returning 0 for dispatch.  This is the UMAC's
  IPC message mechanism.
- Queue table entry 0 (0x415270) is a DCCM control block at 0x8005c4,
  but it is byte-identical before/during/after GT's scan (count byte 13),
  so it is not the scan's message queue.  The queue index the scan uses is
  therefore another entry (the table's other entries did not decode as
  pointers at the assumed stride).
- FUN_4105d4 keeps its PHY state at gp-0xe4 = 0x80013c, but that word
  reads 0x19e10a08, constant before/during/after GT's scan - so it does
  not distinguish the scan either (or the attribution is off, as the
  decompiler does not model this ABI).
- Monitor-mode experiment attempt (LISTENER mac type, filter 0x1847 on
  the final MAC_CONTEXT): the queue stopped right after the interface
  sequence (phy context sent=0, binding sent=0) with record id 0x341c,
  so the monitor test did not execute.  The remaining run-to-run variation
  (even with FLR) keeps making single experiments inconclusive.
- Monitor variant result (reproduced twice): patching the final
  MAC_CONTEXT to LISTENER type with monitor filters stops the queue right
  after the interface sequence (record 0x341c); the PHY context is no
  longer served.  Monitor mode needs its own properly built context, not
  a patched STA payload.  Flag reverted.
- FLR reality check is inconclusive where placed: reading the DCCM
  signature at bring-up start fails (ok=0) both before and after the FLR,
  because MAC access isn't available before apm_init/ownership.  The
  check must run after an apm_init: e.g. apm_init, read signature, FLR,
  re-init, read again.  Run-to-run variation persisting despite FLR keeps
  the "FLR may be virtualized under vfio" suspicion alive.
- FLR REALITY: with MAC access enabled, the DCCM signature at 0x800000
  reads {cafe, 24, c8e8e144, 100} both BEFORE and AFTER the FLR - the
  previous image's data survives, so the FLR is not a real reset under
  vfio.  This explains the persistent run-to-run variability.
- Queue-0 check: both the 0x415284 initializer and the control block at
  0x8005c4 read as code-like values (0xb8027208, 0x22370d0f...), so the
  assumed ring layout does not match; resolving queue-0 needs runtime
  execution, not static reads.
- Host iwlwifi-probe cycle (astia-vfio unbind/bind) DOES change device
  state (DCCM signature differs from the previous run), but it is not
  bit-identical between cycles (a3b0e503... vs a3b8a187...), and in that
  state our startup fails early: after SF_CFG every command (paging,
  SMEM, TX_ANT, PHY_CFG, MCC, BT, PHY context, binding) goes unanswered
  with the 0x71 record.  So the driver currently only works from the
  state a previous Astia boot leaves; it is not robust from arbitrary
  device state, and no true reset is available.  A host-side PCI reset
  (vfio reset ioctl / sysfs reset with root) is the missing primitive.
- Stop-before-start (apm_stop_master + sw_reset at bring-up) does NOT
  fix the iwlwifi-state startup: the runtime still reaches ALIVE but
  paging/SMEM/TX_ANT/PHY_CFG/MCC/BT all go unanswered.  The DCCM
  leftovers of the previous uCode are the likely cause; only a true
  device reset would clear them.  Experiment reverted.
- ROBUSTNESS ESTABLISHED for the complete flow: from the iwlwifi-probe
  state (no init leftovers), with DCCM cleared while the CPU is held in
  reset, the full init->handoff->runtime flow succeeds end to end:
  init calibration complete, runtime ALIVE, live PHY DB 17/17,
  PHY_CFG clean, interface sequence state=2 completed=15, radio
  published.  The earlier failures were specific to the standalone
  runtime mode (run_init_stage=false), which depended on PHY state left
  in DCCM by a previous init run.  The driver is robust when it runs the
  full iwlwifi flow.
- Following the scan-specific DCCM words: 0x800af4 is written by FUN_9acc
  (three sites - timer/TSF style) and FUN_7f2c; 0x800afc by FUN_7f2c;
  0x800b00 by FUN_92a8 and read by FUN_9314.  These are all part of the
  channel/timer engine, not a scan entry point, so the changed words
  reflect tuning activity rather than the scan trigger.

## Handover (final state)

Driver (works on hardware, zero firmware error tables throughout):
FLR/takeover -> init firmware ALIVE -> calibration complete (INIT_COMPLETE,
full PHY DB) -> hand-off -> runtime ALIVE -> live PHY DB replay (17/17) ->
PHY_CFG (REGULAR tuple) -> interface sequence through ADD_STA -> PHY_CONTEXT.
The complete flow succeeds from an arbitrary device state (verified from the
iwlwifi-probe state) because DCCM is cleared with the CPU held in reset and
the device is stopped at bring-up.

Root causes found: TX payload written to TFD slot 0 for every command
(driver.cpp chain explained by this single bug); missing SCD_GP_CTRL
re-application after the stop's D3hot; INIT vs REGULAR PHY_CFG tuple; command
slot too small for PHY DB sections; stale-UKI deployment trap.

Open: scan.  Host inputs match stock iwlwifi exactly; the request is consumed
(SCD rd==wr) and produces no RX (closed index frozen) - dispatch is UMAC
internal.  The UMAC (INIT image, 0x410000) is analyzable; its message loop is
FUN_415884 (fetch FUN_415260, per-type tables at the 0xd6xxxx IPC block, type
10 = channel switch).  The 0xd6 block is not host-readable (0xbadacce1).
Next entry points: FUN_415884 / FUN_415260 / FUN_411a08 / FUN_4105d4.

Environment notes: FLR is not a reliable reset under vfio (DCCM survives;
use the DCCM clear instead); the GT Linux VM on the same card is the
reference; the Astia build directory lives at /tmp/opencode/wifi-intel-build
(reconfigures from this repo).
- Post-sequence liveness: after the interface sequence the FW stops
  fetching command TFDs (echo SCD rd=28 wr=2a, no reply frame, no error
  record).  A queue-drain wait and a longer echo window do not change it.
  This is the same FW-internal quiescence boundary, now with a clean
  measurement.
- Full test suite after all changes: only the known environmental ACPI
  failures (missing test ISOs), no regressions.
- Post-sequence quiescence measured precisely: after the interface
  sequence the FW stops fetching TFDs (rd=28 wr=2a) with GP_CNTRL =
  0x804000d (MAC clock ready, not going to sleep) and no error record.
  Holding NIC access across the doorbell write (like iwlwifi's
  set_cmd_in_flight) does not change it.  The uCode simply stops taking
  the command interrupt in that state - FW-internal.
- Analysis refinement: with rd stuck the SCD never fetches the new TFD,
  so the FH never DMAs it and the uCode never receives an interrupt -
  the blockage is upstream of the uCode's interrupt handling.  Queue
  status 0x9f = txf 7, active 1, wsl 1, plus bit 7.  So the question is
  why the active SCD queue stops fetching after the interface sequence.
- SCD status decode: 0x9f = TXF 7, ACTIVE 1, WSL 1 - the queue is active
  (iwl_scd_txq_set_inactive uses active=0 + scd_act_en=1), so the SCD may
  fetch.  Next link to measure at the stall: FH_TSSR_TX_STATUS channel-7
  idle bit (a busy FH TX DMA for channel 7 would hold the TFD),
  alongside FH_TX_TRB_REG(7).
- Removed the leftover NVM section-10 read from the main flow (a second
  NVM request can never be served and stalls the queue).  The final ECHO
  still stalls afterwards with a single pending TFD (rd=28 wr=29) and no
  error record, so the NVM read was not the cause of the post-sequence
  quiescence.  The DQA_ENABLE reply (which assigns the command queue) was
  never observed in the logs (no group=5 RX), so that hypothesis is
  unverified; the systematic next step is bisecting the interface
  sequence with an interleaved ECHO, tracking slot vs opcode.
- Hypothesis for the post-sequence stall: the FW may switch its command
  input to the DQA-assigned queue once the interface is active, leaving
  our queue-0 doorbell unserviced (matches: all commands up to the end of
  the sequence are served, then rd stops advancing with the queue still
  active).  Next experiment: parameterize the command queue id in
  tx_queue, try queue 4/9, and compare SCD behavior.
- Command queue id 4 tested: the startup and interface sequence still
  complete (state=2 completed=15), the final ECHO still stalls, and
  queue 4's SCD status reads 0x90 (inactive) with rd=wr=0 - so queue 4 is
  not the assigned command queue either.  Reverted to queue 0 (verified
  configuration).
- Bisect of the post-startup stall: the final ECHO already fails with
  ZERO interface steps replayed (rd=19 wr=1a), so the stall follows the
  startup, not the interface sequence.  Holding NIC access across the
  command wait (iwlwifi's apmg_wake_up_wa shape) does not change it, and
  GP_CNTRL shows the MAC awake.  The uCode stops servicing the command
  FIFO some time after the startup completes, regardless of further host
  activity.  (Holding access and the step limit were reverted.)
- Post-startup assert traced over time: the FIRST record after the (working)
  early ECHO is id 0x38, stable for 12 s at 2 s intervals (magic 6,
  r17 = 0); the later 0x71 is only the halt loop overwriting it.  The
  error handler's index globals read 9 (0x8082ac - the FH queue index;
  runtime table entry 9 is a real handler) and 0x14 (0x8001a0 low byte -
  gp base in that handler is uncertain).  Neither is verifiably the
  offending command id.
- Time-resolved fact: an ECHO immediately after PHY_CFG is served, one
  ~13 s later is not, and the 0x38 record appears within ~2 s of the
  early ECHO.
- The 0x38 record was OUR ECHO payload: with empty ECHO payloads the
  record stays zero through all ticks.  But the final ECHO is still not
  fetched (rd=29 wr=2a), so the post-startup stall is independent of that
  assert.  Sequence so far: after PHY_CFG exactly one more command is
  served (the early echo), then the SCD stops fetching with a clean
  record.
- Doorbell re-ring on retry (idempotent re-write of the SCD write
  pointer, to recover a missed command-interrupt edge) does not change
  the post-startup stall either (rd=29 wr=2a persists).  With the MAC
  awake, the queue active, the doorbell landing and no error recorded,
  every host-visible mechanism has now been tried.  The remaining
  behavior is firmware-internal power/state handling that needs uCode
  side visibility.
- Triage-suggested snapshot series (SCD/FH registers + head TFD + one
  ECHO control at each point): every ECHO at t0/+1s/+5s/+10s/+23s was
  served and rd/wr advanced in lockstep; 13 s of pure idle does NOT wedge
  the fetch.  The stall is not idle/timeout-triggered.
- The snapshot fields are identical at healthy and stuck points
  (gp=804000d int=80000000 fhint=40010000 tssr=7ff0003/0 gpctrl=40a01
  en=1 act=1 txfact=ff sts=9f ctx=0 400040 cbbc=7e0080) - they do not
  discriminate.
- At the stuck boundary the head TFD is valid (slot 2d tb=7e22d000 bc=c
  hdr=0.3 seq=2d), FH channel 7 is idle, and reasserting ACTIVE + TXFACT
  and ringing once does NOT move rd (after reassert rd=2d wr=2e).
  Conclusion: the uCode scheduler/handler is holding queue 0; every
  host-visible mechanism has been tried, so the next visibility must be
  uCode-side (DCCM breadcrumb or the FW debug/trace facilities).
- 0x922 decoded (FUN_11960 at 0x11a8e): it calls the assert routine
  FUN_e538(0x922, DAT_ram_0080e564, ...) guarded by a mask check - both
  the 0xf0000 and 0xf00000 fields must be set, and bits 0x40000/0x400000
  must be clear.  The checked word is host-readable DCCM, so the value is
  now recorded by the snapshot instead of a firmware patch: at every
  runtime point 0x80e564 = 0x80e554 = 0xb500be, and no 0x922 is recorded.
  (0xb500be has bit 18 set, so the guard as decompiled does not fire in
  our flow - the branch is mode-dependent; do not over-interpret it.)
- A/B controls after each group: post-PHY_DB ECHO served (rd=1c wr=1c),
  post-MCC ECHO served (rd=1e wr=1e), but the ECHO right after the engine
  replay is never fetched.  All 17 replayed engine steps ARE fetched
  (rd = wr - 1 at the stuck ECHO).
- Bisect with engine_step_limit: limits 8, 4, 2 and 1 all wedge the next
  ECHO.  Skipping DQA_ENABLE with the full sequence STILL wedges, so no
  single command is the trigger - it looks cumulative (the ECHO after a
  burst is never fetched).  The limit=0 control (two back-to-back ECHOs)
  was cut short: tymkgurl went offline during the run and has not
  returned; nothing was rebooted from here.
- Note: healthy snapshots read int=80000000 fhint=40010000; the stuck
  snapshot reads int=0 fhint=0 (may be timing, not yet conclusive).
- CORRECTION (supersedes the "post-burst fetch stall" above): the
  "stall" was OUR OWN binding_probe.  After the engine replay the driver
  sent BINDING_CONTEXT (0x2b, group 0) with a malformed 28-byte payload;
  the FW asserted (post-binding err0=6 err1=340a ...), halted, and never
  fetched the following ECHOs.  The bisect with engine_step_limit
  1/2/4/8/0 all landed on the same post-binding ECHO, which is why no
  single replayed command looked like the trigger.
- With binding_probe disabled, the FULL captured replay + PHY_CONTEXT
  runs clean: post-engine ECHO served (rd=2f wr=2f), final ECHO replied
  (rd=30 wr=30), and the driver reaches "radio published".  Every
  command in the interface sequence is now consumed by the firmware.
- Next: fix the BINDING_CONTEXT payload against Linux iwlwifi
  (iwl_mvm_binding_cmd / struct iwl_binding_cmd) and re-enable it.
- FIX: BINDING_CONTEXT (0x2b) must use the V1 24-byte struct on the
  8265.  Linux iwlwifi sends struct iwl_binding_cmd (28 bytes with
  lmac_id) only when the firmware advertises
  IWL_UCODE_TLV_CAPA_BINDING_CDB_SUPPORT; otherwise it sends
  struct iwl_binding_cmd_v1 (id_and_color, action, macs[3], phy = 24
  bytes).  The 8265 is not CDB, and the 28-byte payload asserted
  (record id 0x340a).  With the 24-byte V1 payload the firmware replies
  (rx cmd=2b group=0 len=8), the error table stays zero, the post-engine
  and final ECHOs are served, and the driver reaches "radio published".
- SCAN NOW WORKS (blocked earlier only by the binding stall): with the
  V1 binding fix and scan_probe enabled, SCAN_CFG (0x0c) is acknowledged,
  SCAN_REQUEST (0x0d group 1) is consumed (rd/wr 30->31, error table
  stays zero), the firmware sends cmd=0x0d group=1, and 10 RX frames
  arrive in the 10 s drain: 0xc0 (len 76) / 0xc1 (len 352, 284, 408)
  pairs plus 0xc9 len 8 [0x5504c], matching the GT scan signature.  The
  run still reaches "radio published".
- Scan API implemented: scan.hpp/scan.cpp parse REPLY_RX_MPDU (0xc1)
  payloads (4-byte iwl_rx_mpdu_res_start, 802.11 frame at +4, IEs at
  +40): BSSID from address 3, SSID (element 0), channel (DS element 3),
  WPA2-PSK from RSN element 48, merged by BSSID (max 32 entries).
  radio::scan() sends SCAN_CFG (0x0c) and the captured scan request
  (0x0d), drains up to 8 s parsing 0xc1 frames; radio::scan_results()
  copies the table.  On hardware: scan probe ok=1, 4-5 BSS entries with
  real SSIDs (e.g. vlan_50, Reflektor, hidden), channels 1/11/36 and
  sec=1; echo still replied and radio published.  Signal is 0 for now
  (REPLY_RX_PHY_CMD 0xc0 carries it; not parsed yet).  New host test
  intel8265_scan_unit; 8/8 intel8265 tests pass.
- Verified through wpad + netlink on hardware: `wpad list` shows
  0 hwsim, 1 iwl8265; `wpad scan 1` triggers radio::scan (kernel log
  scan done accepted=1, bss=5); `wpad results 1` lists the real BSSs
  (AP_Eksploatacja ch1, vlan_50 ch6, ksiegowa_gosc ch7,
  Hewelianum_Biurowa ch11, hidden ch44, all wpa2); `wpad dbus` +
  `dbus-ctl scan 1` returns the same rows over D-Bus.
  Required a netlink dump fix in the Astia tree: dump requests now
  carry an optional body to fill handlers and wifi GET_SCAN accepts an
  astia_wifi_interface selector (previously hardcoded to device 0).
  The in-probe scan_probe is left off (false); scans come from netlink.
- Target AP found: SSID "🤫🧏‍♂️ wifimaxxing" = 29 bytes
  f0 9f a4 ab f0 9f a7 8f e2 80 8d e2 99 82 ef b8 8f 20 77 69 66 69
  6d 61 78 78 69 6e 67 (ZWJ sequence + space + wifimaxxing), channel 1,
  WPA2-PSK (RSN), observed BSSID d6:67:6e:36:4c:35 (may be randomized).
  Scan results now accumulate across radio::scan() calls (table cleared
  only at construction), and each BSS log includes hex SSID, sec, BSSID.
  One PL MCC experiment (source 1 = MCC_SOURCE_ME) returned status 4
  (illegal) and is reverted to the GT capture form (ZZ, source 0x10).
  A scan during that experiment reported complete=1; with ZZ complete
  is usually not seen within the 8 s window.  (Inconclusive.)
- Wired up radio::connect(ssid, passphrase): finds the exact SSID bytes
  in the scan table (rescans once if absent), logs target BSSID/channel/
  cipher, then stops: the association path is not implemented yet.
  Verified through `wpad connect 1 '<ssid>' vivasawczuk`: driver logs
  "connect: target bssid=d6:67:6e:36:4c:35 ch=1 sec=1" then "connect:
  association path not implemented yet", wpad rc=1.
- Next for association: TX data/mgmt queue 1 (captured ADD_STA sta 1 /
  SCD_QUEUE_CFG tid 8, fifo 5, window 64), TFD with TX_CMD+802.11 hdr+
  payload, open-system auth + assoc frames, ADD_STA for AP, MAC_CONTEXT
  filter for data/EAPOL RX, ADD_STA_KEY, and a background RX/EAPOL
  event path into the wifi netlink layer.
- Station association and WPA2-PSK verified on the 8265 with a real AP:
  open-system auth (status 0) and association (status 0, AID 3) complete
  through queue 5, the MAC context gets `is_assoc`/AID/beacon/DTIM/listen,
  ADD_STA carries the AID, and queue 5 is switched from management TID 8 to
  non-QoS data TID 0 (non-aggregate, FIFO 3).  The netlink EAPOL event path
  delivers M1 to wpad and sends M2/M4 as 802.11 data frames (LLC/SNAP) on
  queue 5; hostapd rejected an M2 with empty Key Data because it classifies
  zero-length Key Data as message 4/4, so M2 now carries the same RSN IE as
  the association request.  The full 4-way handshake completes, ADD_STA_KEY
  v1 installs pairwise and group CCMP keys, the firmware error table stays
  zero, and `wpad list` reports `1 iwl8265 connected`.

- Station data plane verified with dhcpcd on real hardware: the 8265
  driver publishes an Ethernet netdev (`wln0`, MTU 1500) bound through
  `net::bus`, sends/receives 802.11 data frames on DQA queue 5 with CCMP
  offloaded to the firmware (TA/PN header + inline pairwise key in TX_CMD,
  RX accepts firmware-decrypted CCM with MIC_OK), and completes the
  TX/RX exchange.  `dhcpcd -i wln0 -1` obtained 192.168.0.6/24, router
  192.168.0.1 and DNS 192.168.0.1 via DHCP OFFER/ACK; `netctl` shows the
  address and default route on wln0.  Also raised the kernel's
  cross-module symbol table capacity (the eth/ip/udp/tcp/wifi modules
  together export more than the old 256-symbol limit).
