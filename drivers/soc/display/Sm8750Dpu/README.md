# Sm8750Dpu

piano's display processor for native macOS 27: the SM8750 MDSS / DPU 12.0 that scans the boot framebuffer out to the NT36532 panel
through two bonded DSI 6G controllers. **Level 1**: a read-only survey of what the boot stages left driving the panel, so that the
zero-copy flips (B1b) and Night Light (B1d) start from measured facts. **Level 2 (B1b)**: the zero-copy
flips, a ladder of four steps (`sm8750-dpu-flip=1..4`), the last of which serves NativeGopDisplay (`native-gop-display-flip=1`).

- `sm8750-dpu=1`: the display clocks first (nothing of MDSS is loaded unless GCC's display AHB, the MDSS GDSC, its AHB and the MDP
  clock are on), then every pipe, CTL, layer mixer, DSPP (PCC/GC), MERGE_3D, DSC encoder, INTF, both DSI controllers and both DSI
  PHYs (a PLL only while the boot left it powered); the panel ID pin; the apps SMMU's entries and bank for the DPU's streams 0x800-0x803; the refresh measured from INTF1/INTF2's frame counters
  read twice; the path and what a zero-copy flip would write. Every MMIO access is a load; no store at all. NativeGopDisplay is not
  touched. `sm8750-dpu-ahb-vote=1|2` (`DpuAhbVote.h`) adds the one register level 1 may write, GCC_DISP_AHB_CBCR, before the survey,
  under Sm8750Gpu's GCC vote lock: 1 its enable if clear and the gate's GCC check by Linux's rule (enabled and hardware-gated counts
  as on, as the tablet reads it), 2 also hardware gating off (forced on, CLK_OFF must clear); undone after the survey unless a later
  stage reads MDSS.
- `sm8750-dpu=2`: level 1, then B1b on the same thread: the pipes the survey found on the boot framebuffer re-pointed by their
  source address and stride with one CTL flush, latched at the next frame (the vsync interrupt, SPI 83, enabled only around a flush);
  step 1 re-flushes their own addresses, step 2 shifts the boot framebuffer by 64 rows for 2 s, step 3 reprograms the DPU stream's own
  SMMU bank in place (identity blocks for 2-4 GiB plus four 64 MiB windows below 2 GiB, never moving the stream) and shows a test
  pattern through a window, step 4 maps each IOSurface NativeGopDisplay hands over into a window and flips to it. A missed latch
  refuses that frame (NativeGopDisplay copies it); an underrun or an SMMU fault is told and counted (`sm8750-dpu-underruns`,
  `sm8750-dpu-smmu-faults`) and the frame stays. Only a failed step of the ladder leaves flips off for the boot.
- Writing slices, each inert without its own argument (and all on top of `sm8750-dpu` >= 1): `sm8750-dpu-pcc=1|2` (B1d: Night
  Light in the DSPPs' PCC from macOS's colour matrices), `sm8750-dpu-panel=1` (B1e: the panel's light sleep with display sleep over the
  DSI command FIFO, the timing engines stopped slave first). One thread, its own page maps and a store guard that cannot reach TLMM.
- Both `sm8750-dpu-pcc=1` and `native-gop-display-night-shift=1` ship on desktop. Night Shift clears the experimental PCC selector because both need the same PCC.
- `sm8750-dpu-cold=0|1|2|3` (`DpuCold.h`, default 3): a system sleep with the internal display off powers the display off after the
  timing engines stop, the way Linux does: 1 the panel (display-off, sleep-in, reset, LCD bias, vddio), 2 also both DSI hosts' link
  clocks, the DSI PLL and both PHYs, 3 also MDSS (VBIF halted, its clocks, the GDSC, the DISPCC PLLs) with MMCX's sleep vote at 0. At
  wake MMCX is voted back and confirmed, then the display is rebuilt from the words read at sleep entry (the boot's link, PHY, PLL
  and clock words, the DPU's configuration) and the panel re-initialised with the board's on-commands. A power-off step that fails
  puts back what it took down (the panel keeps its power); a failed rebuild leaves the display dark without touching unpowered
  blocks; either turns the cold path off for the boot. 0 keeps the panel powered through the sleep (only the timing engines stop).
  `sysctl machdep.sm8750_dpu_cold=N` sets the depth of the next sleeps, from 0 up to the boot's value, so one boot can compare
  depths. Lines: `cold #N: off to depth ...`, `cold #N: on from depth ...`.

### Fault resilience, frame hold, and scaling

- **SMMU `SCTLR.HUPCF` fault resilience (`DpuSmmu.h`, `Sm8750DpuFlipClient.h`):** the flip ABI is version 8 ([`kSm8750DpuFlipVersion`](Sm8750DpuFlipClient.h), `8u`). Rebuild flip clients against the matching header. Separately, the SMMU SCTLR sets `HUPCF` so transient context faults are logged and cleared without stalling the entire display pipeline.
- **`gop-shot` frame hold:** `NativeGopDisplay` and `userland/gop-shot/` capture clean frames using shared `GopShot.h` layout and display-hold synchronization (`gop-shot` tests capture format only, not synchronization).
- **Scaling.** `DpuScale.h` maintains continuous QSEED4 phase across full-panel VIG splits, including 2×1600 and 4×800. Ordinary builds use ten 33-word QSEED3LITE filters from the OnePlus `DpuScaleLut.h`. The public prebuilt export excludes that table and generates a separable linear filter. Label each variant and compare seams at the same mode and refresh.
- **Completion.** The compositor can move a scaled cursor independently during GPU fence waits only when the four-mixer hardware cursor path is enabled. On the two-mixer BOE panel, WindowServer composites the software cursor by default (`native-gop-display-hw-cursor=0`). A moving cursor does not prove a completed desktop flip. Count DPU underruns and SMMU faults separately from GPU page faults. GPU ABI 2 uses submit selector 7 independently of the display flip ABI.

On BOE and CSOT paths, startup geometry determines QSEED4 eligibility. Both full-panel `VIG0+VIG1 → LM0+LM1` (2×1600) and 4×800 qualify. The independent `DMA4+DMA5` hardware cursor requires four mixers. Two-mixer BOE defaults to `native-gop-display-hw-cursor=0` with a WindowServer-composited cursor and direct flips.

The five HiDPI modes use these 2× canvases in order 150% `4266x2848` · 175% `3658x2442` · 200% `3200x2136` · 225% `2844x1898` · 250% `2560x1708`. At 200% a full frame at the origin is native and needs no resampling. For 250%, pass logical dimensions to `piano-bench modes 1280x854`. The BOE `35-02-0b` sweep recorded zero underruns, decode errors, SMMU faults and latch timeouts across all five. Check scaler readiness (`sm8750-dpu-scale-ready=Yes`), presentation (`result=shown`) and copy count (`frames-copied=0`) separately. Compare public linear and ordinary LUT builds at equal mode and refresh rate.

MDSS power loss clears coefficient RAM. Cold wake reloads QSEED4 LUTs before `CTL_FLUSH` only for enabled scalers on VIGs selected by active CTL pipe/fetch masks. Physical CSOT `42-02-0a` and visual checks after scaled cold wake remain pending.

Architecture and integration details: [docs/ARCHITECTURE.en.md](../../../../docs/ARCHITECTURE.en.md). The cold path (`sm8750-dpu-cold`)
is described above and in `DpuCold.h`.

| File | What |
|---|---|
| `Sm8750Dpu.cpp` | the IOService on IOPlatformExpertDevice; the survey thread, its log lines and the `sm8750-dpu-survey` property; level 2 hands over to `DpuFlip.cpp` and forwards `callPlatformFunction` |
| `DpuSurvey.h` | portable: what level 1 reads (no store in the file), the clock gate, the decoders, the path and route verdicts, the walk |
| `DpuAhbVote.h` | portable: `sm8750-dpu-ahb-vote`, the GCC display AHB branch's enable / hardware gating under the GCC vote lock, and its undo |
| `DpuHw.h` | the facts, each with its source, including the blocks level 1 does not read |
| `DpuSmmu.h` | portable (B1b): the DPU's SMMU bank in place: geometry and plan (stage 1 or 2 from the bank), the table and windows, the enable and its exact undo, the TLB sync, the window slots |
| `DpuFlip.h` | portable (B1b): the flip path from the survey, program and latch, the ladder steps and their revert, the `Sm8750DpuFlip` service, the rate-limited log |
| `DpuFlip.cpp`, `DpuFlipKernel.h` | B1b's kernel side: MMIO and SMMU pages, SPI 83, table and surface memory, cache cleans, the test pattern, the watch, the boot arguments |
| `Sm8750DpuFlipClient.h` | the `Sm8750DpuFlip` request NativeGopDisplay sends (header only, no link dependency) |
| `tests/` | host tests registered in `tests/host-tests.toml` (`display`, `display-swap-timeline`) |
| `DpuSlices.h` | portable: what B1d/B1e share: the Io, the store guard, the live path, frame edges, line windows, latches, the rate |
| `DpuPcc.h`, `DpuPanel.h` | portable: B1d's conversion and stores, B1e's DCS FIFO packets and sleep/wake |
| `DpuScale.h`, `DpuScaleLut.h` | Split-pipe scaling with generated linear coefficients for public prebuilt builds or the ordinary 10×33 table |
| `DpuSlices.cpp` | the slices in the kernel: arguments, the worker thread, page maps, the platform functions NativeGopDisplay calls; the sleep actions and the cold path's maps, RPMh votes and log lines |
| `DpuCold.h` | portable: the cold path's capture, power-off and rebuild by depth, its store list |

Build: `tools/build` (`boards/piano/kc-modules.txt`). `Sm8750Dpu` is inert without `sm8750-dpu`. Sources and licences: `UPSTREAM`, `LICENSE` (BSD-2-Clause-Patent).
