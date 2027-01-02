# Sm8750Wifi

The Qualcomm WCN7860 Wi-Fi (PCI 17cb:110e on PCIe0, `pcie@1c00000`) for native macOS 27 on piano. **Levels 1 to 8**: the survey,
the power sequence, the PCIe0 link, the firmware over MHI, the WLAN firmware's QMI service over the chip's IPC router channels,
the copy engine / host transport / passive scan, association (STA), and the full data path (`Sm8750Wifi` + `Sm8750WifiEthernet` +
`Sm8750AirLink`). **Desktop builds on `piano` enable `sm8750-wifi=8` by default** (`tools/build`). The driver implements
root-port MSI (GIC SPI 141), band and DFS selection, AWDL A-MSDU and native
802.1X Enterprise (`org.piano.driver.Sm8750Wifi.8021x`). Each level includes the ones below it and nothing runs without `sm8750-wifi`.

PCIe0's separate global IRQ (GIC SPI 140) protects BAR0 from level 4 onward. A link loss enables the PARF
outbound blocker, stops BAR0 and endpoint configuration accesses and wakes the ladder for a cold restart.
The cached PCIe report includes the cumulative `link_down` count. Link-loss recovery has host-model coverage only.

Level 8 has three experimental, independent idle requests. Each defaults to 0. Set 1 to request it, or 0 to withdraw it.
The sysctls report requests. Only the worker applies them, with a live interrupt line and system sleep power-off enabled.

| Policy | Boot argument | Writable sysctl | Eligibility |
| --- | --- | --- | --- |
| Pure ASPM L1 | `sm8750-wifi-aspm` | `machdep.sm8750_wifi_aspm` | Multi-MSI, readable capability lists and compatible exit latencies |
| MHI M2 | `sm8750-wifi-mhipm` | `machdep.sm8750_wifi_mhipm` | Multi-MSI and a valid level 4 DEV_WAKE vote |
| WMI IMPS | `sm8750-wifi-imps` | `machdep.sm8750_wifi_imps` | Between joins with a valid level 4 DEV_WAKE vote, no AWDL, scan or traffic and credits for exit |

Test in that order. Read `machdep.sm8750_wifi_pcie_pm` for the cached last L1 setting and cumulative M2 requests and
IMPS entry commands. These three fields are always present and use cached values only. With ASPM off, the existing
link and L1SS telemetry probe is unchanged. Only an enable request reads endpoint Device Capabilities.
IMPS keeps DEV_WAKE held through exit even with M2 disabled. Setting `sm8750-wifi-wake=0` prevents both IMPS
and M2 requests from taking effect. These policies have host coverage only.
Adapted from yzddmr6/onepluspad-2pro-macos PR #1164 at `b426ffda6bc8c50d0e9576190745d258f6f4f310`.

- `sm8750-wifi=1`: GCC (the PCIe0 and PHY power domains, resets, branch clocks and votes), TCSR, TLMM (WLAN_EN, SW_CTRL, PERST#,
  CLKREQ#, WAKE#), the controller (PARF, DBI, iATU) and the PHY (PCS) only when powered and clocked, the SMMU entries of streams
  0x1400/0x1401, the supplies' RPMh resources in the AOP command database. Every MMIO access is a load.
  `sm8750-wifi-spmi=1` adds the supplies' PMIC regulators and the BT_EN / sleep clock pins over the SPMI observer channel (the only
  stores: that channel's read commands).
- `sm8750-wifi=2`: the six PMU rails by RPMh on apps DRV-2 (mode NPM, the voltage piano's own DT asks for, enable — one transaction
  per rail under Sm8750Gpu's DRV-2 lock), with the PMIC read back before and after; PERST# low, CLKREQ# to its PCIe function,
  WLAN_EN low 150 ms then high, the PMU's 50 ms, SW_CTRL read. The PCIe PHY's two LDOs — one of them the UFS PHY's PLL supply — get
  no command at all and are only checked for not having moved.
- `sm8750-wifi=3`: the PCIe NoC's bus clock manager `SN4` voted first (the chip's DMA path, as pcie-qcom votes it before the
  controller's clocks; withdrawn wherever the chip is given up; `sm8750-wifi-noc=0` skips it), the GDSCs out of collapse, the
  aux/rchng RCG sources, the branch votes (under Sm8750Gpu's GCC vote lock), the
  TCSR reference gate, the two block resets, the PARF set-up, the 128-write QMP v7 PHY sequence, the endpoint's BDF-to-SID entry,
  the root port, PERST# released at least 100 ms after it went low, the LTSSM, L0, the configuration window and `17cb:110e`, the
  memory window, BAR0's size and address, and stream 0x1401 through an SMMU bypass context bank.
- `sm8750-wifi=4` uses a 24 MiB DMA window and BAR0's MHI block. The driver checks the supplied `amss20.bin`
  in the window against the stock file's SHA-256 and follows the chip host's sequence
  before the doorbell (`WifiPbl.h`): ath12k's whole power-on reset of the chip (`sm8750-wifi-socreset=0` skips it), the BHIe
  receive vector block cleared, MSI on and taken by the root port's own receiver (`WifiIrq.h`); BHI for the boot
  loader (its status cleared first), the MHI contexts once the device reports READY (`sm8750-wifi-ctxearly=1` also writes them
  before the doorbell, as the boots before 2026-11-12's fourth round did), BHIe for the second ELF, mission mode. Polled. The
  MHI/BHI/BHIe block is logged before the doorbell, every change of its status words while waiting, the TLP counters of both
  ends of the link (`sm8750-wifi-ras=0` disables this), and after a failure where the chip's DMA went (PCI status, AER, the SMMU's faults, the
  interrupts taken, whether the image is still the stock one). Since the fifth round:
  the crash dump's segments and vector table are given to the chip right after the receive block's clear (`sm8750-wifi-rddm=0`
  skips it), and read back and decoded whenever the firmware later reports its crash dump environment or a system error; the
  ladder's lines from the doorbell on are held (`sm8750-wifi-defer=0` disables this), since a console line held this thread for 2 s right
  after mission mode in wifi-4a, and since the sixth round printed by a helper thread at every phase change and within a second,
  which also watches each level's hard deadline (`sm8750-wifi-deadline`); mission mode asserts the device wake doorbell
  (`sm8750-wifi-wake=0` disables this); the MHI rings sit at multiples of their own length and the context arrays on pages of their own, as the
  MHI host allocates them.
- `sm8750-wifi=5`: the chip's two IPC router channels (20 out, 21 in) over MHI with their rings and 8 KiB buffers in the same
  window (64 MiB by default at this level), the IPC router itself (hello, the firmware's service announcement), and the WLAN
  firmware's QMI service: the radio's capability, the indication registration, the host capability, the firmware's memory regions
  answered out of the window, the chip's capability, the regulatory database and the region-selected `bdwlan.elf` in 6 KiB segments,
  the PHY and auxiliary microcodes by address, the trace configuration, and the firmware's ready indication — the level's gate.
  These files come from the verified owner set. `sm8750-wifi-mode=1` also sends the firmware's options, the host's
  copy-engine configuration (with the shadow register list under `sm8750-wifi-shadow=1`) and the mode, which is level 6's doorway;
  `sm8750-wifi-iova=1` gives the endpoint's stream a translating context bank whose 32-bit window maps the DMA window, the only way
  to hand this chip a 32-bit address (piano's XNU memory is all above 4 GiB).
- `sm8750-wifi=6`: the copy engine's four pipes in the same window (a source, a destination and a destination-status ring each,
  programmed through BAR0's window register, read through the chip's own pointers in host memory), the host transport's
  handshake (its ready message, the firmware's message interface connected, set-up complete, the credit accounting), that
  interface's service-ready and ready events, the host's initialisation with this chip's 72-word resource configuration, a
  station virtual device, and a **passive scan**: the networks it finds are logged (the address masked unless
  `sm8750-wifi-bssid=1`) and published as the property `sm8750-wifi-scan`. Then the teardown: the scan stopped, the device
  deleted, the rings disabled. `sm8750-wifi-band=0` scans only the 2.4 GHz band; `sm8750-wifi-wmitimeout` and
  `sm8750-wifi-scanwait` are the deadlines. `sm8750-wifi=6` defaults to `sm8750-wifi-mode=1`. Explicit `sm8750-wifi-mode=0` stops the pass before level 6. No association, no keys, no data path.
- `sm8750-wifi=7` joins using `WifiSta.h`. Match profile security and
  BSSID preference, then consider band, RSSI and DFS. With band preference
  enabled, 5 GHz below −82 dBm by default falls behind 2.4 GHz.
  Power save starts off at each association.
- Desktop `sm8750-wifi=8` enables the data path with `sm8750-wifi-iova=1`,
  `sm8750-wifi-apple80211=1`, `sm8750-wifi-native-boot=1` and
  `sm8750-wifi-sleepoff=2`. Apply requested STA power save after port
  open and suppress it during AWDL. Boot uses `sm8750-wifi-ps=1` and
  runtime uses `machdep.sm8750_wifi_ps`.
- The macOS side (`Sm8750WifiEthernet.cpp`, its own kext): an `IOEthernetController` on Sm8750Wifi publishing the built-in
  primary `en0`, **link down** until the station's port opens. Sm8750Wifi carries what a Mac's device tree carries on its Wi-Fi
  function (`built-in`, `network-interface-unit-en` = 0, `local-mac-address`) and registers at its start, at every level, so
  `en0` is there from the boot on whatever the firmware and the radio do. Userland services (`sm8750-wifi-join`, `sm8750-wifi-supplicant`,
  `sm8750-wifi-controls`, `sm8750-airportd-kick`, and `wcn7860-firmware`) live under `userland/wifi-services/`.
- Level 8 sleep mode 0 leaves the radio on. Mode 1 stops until next
  boot and defaults below level 8. Mode 2 defaults at level 8, restarts
  from level 2 and rejoins. Without restart support mode 2 becomes 1.

### Control TX reserves and diagnostics

- **Dedicated control headroom** (`WifiDp.h`, `WifiNet.h`): reserves 16 TX DMA cookies (`kDpTxControlReserve`) and 4 TCL descriptor slots (`kDpTclControlReserve`) exclusively for control frames (EAPOL-Key, native EAP) so stalled data traffic cannot starve handshakes or rekeys on 2.4 GHz or during 5 GHz switches.
- **Priority control queue & reaping**: splits control frames into `gCtrlTxQueue` (16 slots, 15 usable), drained strictly ahead of `gTxQueue` via `netDrainPriority()`. Reaps `WBM2SW0` completions before locking whenever `dpTxDataFree(dp) == 0`.
- **Exact busy accounting & teardown drain**: tracks `txBusy` / `txControlBusy` directly (immune to `txBadCookie`). `dpTeardownDrain()` waits up to 500 ms for completions after teardown, skipping pinned-cookie restart on stop, radio-off, or chip death, and restarting otherwise when `dpTxPinnedNeedsRestart()` stays true.
- **Read-only diagnostics & peer flush**: `machdep.sm8750_wifi_txstats` exposes a cached 1024-byte read-only TX report (zero MMIO) alongside extended `level8Status()`. Opt-in `sm8750-wifi-peerflush=1` (default `0`) sends `WMI_PEER_FLUSH_TIDS` before `WMI_PEER_DELETE` on STA teardown for A/B testing.

Architecture and security details: [docs/ARCHITECTURE.en.md](../../../../docs/ARCHITECTURE.en.md) and [SECURITY.en.md](../../../../SECURITY.en.md).

| File | What |
|---|---|
| `Sm8750Wifi.cpp` | the IOService on IOPlatformExpertDevice: the survey thread, the mapped windows, the logged writes, the RPMh transactions, the SPMI reads, the SMMU stream, the DMA window, BAR0, the levels' reports and the `sm8750-wifi-survey` / `sm8750-wifi-link` properties |
| `WifiSurvey.h` | portable: what level 1 reads and the gates that keep it off unpowered blocks (no store in the file), decoders, the SMMU scan, the cmd-db lookup, the PMIC survey |
| `WifiBringup.h` | portable: levels 2 and 3 — the writes, their order, read-backs, bounded polls, what each failure leaves behind |
| `WifiPhySeq.h` | the PHY sequence table and its provenance note (PaganiWifi, from the 13T's vendor device tree) |
| `WifiMhi.h` | portable: the firmware file's layout, the DMA arena, the BHIe vector table, the BHI/BHIe boot machine, the MHI contexts |
| `WifiPbl.h` | portable: level 4 before the doorbell — the chip's power-on reset, the endpoint's MSI switched on, the RAS DES TLP counters, the image hashed as the chip reads it |
| `WifiIrq.h` | portable: the interrupt from level 4 on — the root port's MSI receiver (GIC SPI 141), masked by the first MSI until the ladder's thread sleeps again, and that thread's sleep: until an interrupt, another thread's kick or a deadline, a second at most, 10 ms while interrupts are lost |
| `WifiSha256.h` | portable SHA-256 (FIPS 180-4) for that check, after Sm8750Audio's (`UPSTREAM`) |
| `WifiChannels.h` | portable: level 5's transport — the two IPC router channels' contexts and rings, their preparation and start commands, the receive buffers (only on a running channel 21), a send, the event walk (a completion names the ring element: per-element buffer records and the host's read pointer), and the M0 answer |
| `WifiRddm.h` | portable: the firmware's crash dump (RDDM) over BHIe — the segments and vector table given before the boot, the receive status, and the bounded decode (the header's files, the failure reason, error-like strings only when there is no reason; the serial masked) |
| `WifiQmi.h` | portable: the QMI message writer and the typed readers over the copied codec's parse |
| `WifiWlfw.h` | portable: the WLAN firmware's message set and the step machine, the memory answer, the downloads, the copy-engine configuration and the shadow list, every answer and indication to the owner with its result and error codes, the board file for a board identifier |
| `WifiSmmuWindow.h` | compatibility forwarding shim to `drivers/common/smmu/Sm8750SmmuWindow.h` (the 32-bit window for stream 0x1401: a translating context bank and its two-page table; `UPSTREAM`) |
| `WifiQrtr.c/.h` | the IPC router and QMI codec, a copy of Sm8750Power's with its additions and one change, the flow-control answer naming our port (P21; `UPSTREAM`; Sm8750Power is not modified) |
| `../WifiFirmware.cpp` | Linked piano implementation. Validates the full set submitted by the privileged loader and reports `System`. |
| `WifiFirmware.c/.h` | Alternate FAT reader for `modem_a` with `modem_b` fallback. The piano kext links the C++ implementation. |
| `WifiCe.h` | portable: level 6's copy engine — the three rings of a pipe, their registers, a send, the receive buffers, the event walk, the teardown |
| `WifiHtc.h` | portable: the host transport — the header, the ready message, a service connected, set-up complete, the credit records |
| `WifiWmi.h` | portable: the firmware's message interface — the codec, the initialisation, the capability and ready events, a virtual device, the scan, the management-frame parse and the scan list |
| `WifiLink.h` | portable: level 6's ladder over those three, as one step machine with a clock and one outstanding command; with level 7 it keeps the device after the scan and hands its transport over (an event hook, `linkSendWmi`) |
| `WifiSta.h` | portable: level 7, the join — the profile's network chosen from the scan list, the station's parameters, the peer and its HTT peer map, its default routing and 17 reorder queues, the start, Open System authentication, the association, the peer's association, the station up, the watch, the teardown |
| `WifiNameScan.h` | portable: level 7, the menu's scans for names the scan list does not name (networks that hide them: "Join Other Network", the auto-join of a saved hidden network) — active scans whose probes carry the names, 5 GHz then 2.4 GHz; the SCAN_REQ returns at once and the scan's end is reported when they ran |
| `WifiDp.h` | portable: level 8, the data path — the transmit, completion, reorder, exception, release and idle link rings the host programs itself, the reorder unit's set-up, the receive ring selection, the receive turn (frames out of their buffers, EAPOL told apart, every buffer posted again) and a frame sent |
| `WifiNet.h`, `Sm8750WifiNet.h` | the network boundary: `Sm8750WifiNet.h` is the C contract en0 and user space include (the in-kernel frame interface, the 802.1X port's messages); `WifiNet.h` its portable side (the messages read and built, EAPOL frames wrapped, the handshake's messages named, the frame queue, the keys' order) |
| `WifiDot11.h` | portable: the 802.11 frames of the join (authentication, association request with the RSN element, the answers, deauthentication), from IEEE 802.11 |
| `WifiProfile.h` | the join profile's structure and rules, shared with `userland/wifi-services/sm8750-wifi-join` |
| `Sm8750WifiEthernet.cpp` | the macOS side: the built-in primary `en0`, and with level 8 the station's 802.3 frames and link through Sm8750Wifi's boundary; its own kext, matched on Sm8750Wifi from the boot on, linked against Sm8750Wifi |
| `WifiHw.h` | the register facts, each with its source |
| `SmmuStream.h` | namespace-aliasing shim to `drivers/common/smmu/Sm8750SmmuStream.h` |
| `SpmiObserver.h` | Compatibility bridge to `drivers/common/include/Sm8750SpmiObserverCore.h` |
| `tests/wifi_host.cpp` | host tests of level 1 against register models (gates, decoders, SMMU, cmd-db, PMIC) |
| `tests/bringup_host.cpp` | host tests of levels 2–4: the rail votes and their rules, the pin and PHY order, the link polls and timeouts, configuration space and BAR sizing, the MHI boot, each with injected faults |
| `tests/irq_host.cpp` | host tests of the interrupt: the receiver against a model of its registers and line, the sleep call by call and against a chip on another thread |
| `tests/qmi_host.cpp` | host tests of level 5: the QMI codec, the copied router, the two MHI channels, the firmware's service and the 32-bit window, each with injected faults |
| `tests/wmi_host.cpp` | host tests of level 6: the copy engine's registers and rings against a model of the chip, the transport's handshake and credits, the initialisation's TLVs, the scan and its list, the hand-off to level 7, each with injected faults |
| `tests/assoc_host.cpp`, `tests/sta_host.cpp` | host tests of level 7: its messages read back as the firmware reads them; the frames, the choice, the reorder queues, the peer map and the whole join against a firmware and access-point model (refusals, silence, a late profile, a disconnect, a stop), and the menu's scans for hidden networks' names before their join |
| `tests/dp_host.cpp`, `tests/net_host.cpp` | host tests of level 8: the rings' registers, the received frames and their buffers, a frame sent and its completion against a ring model; the 802.1X port's messages, the EAPOL frames, the frame queue and the keys' order |

On piano the six WCN7860 files come from owner-side read-only collection of `modem_a` or the matching private input tree. The assembled desktop maps them read-only at `/Library/Firmware/WCN7860/` through Project. `userland/wifi-services/firmware.c` submits chunks with administrator privilege. `tools/build-support/wifi-kexts.py` links `drivers/soc/wifi/WifiFirmware.cpp`. The kext starts its worker only after the set passes validation. The public installer and archives contain no proprietary radio files.

Collection uses the hardware region in `androidboot.hwc`. CN requires `image/peach/bd_p81.elf` and an explicit non-CN region requires `image/peach/bd_p81gl.elf`. Only an absent or unknown region allows trying Global if the CN file is missing. Both map to `WCN7860/bdwlan.elf`. For files differing from their original pins, the kext checks the length and SHA-256 against `EFI/DARWIN/firmware/current/COMPLETE`. Global selection has synthetic host coverage only.

On BOE `OS4.0.6.0.XPYCN` the RAM installer brought up WCN7860 hw2.0 at PCIe Gen 3 ×2 and found more than 20 access points. This scan did not test release downloads. The keyless macOS desktop separately reported a 2402 Mbps `en0` link at −25 dBm.

These observations establish scan and desktop link results only. End-to-end AirDrop remains pending on piano. See [hardware support](../../../../README.en.md#hardware-support-status).

Build: `tools/build` (`boards/piano/kc-modules.txt` links `Sm8750Wifi`, `Sm8750WifiEthernet`, and `Sm8750AirLink`; userland services live in `userland/wifi-services/`). Host tests are registered in `tests/host-tests.toml` (`wifi-host`, `wifi-datapath` [includes `tests/irq_host.cpp`], `wifi-en0`, `wifi-supplicant-sae`, `wifi-awdl-abi`, `wifi-airlink`, `wifi-pcie-sleep`, `wifi-controls-desktop-gate`, and `wifi-iouc-host`). Sources and licences: `UPSTREAM`, `LICENSE` (BSD-2-Clause-Patent).
