# Sm8750XhciHost

The smallest subclass of the kernel collection's generic Apple xHCI driver (`AppleUSBXHCI`) that piano's Qualcomm DWC3 controller needs (path **A2**). No instance field, and exactly **four** of the class's 427 virtual slots:

| Slot | Macro | What | Why |
|---:|---|---|---|
| 292 | `XHCI_DESIRED_POWER` | desired/default power state: 3 (on) | without Apple's Type-C transport an idle root port would let the controller fall to a state nothing wakes it from; our role manager creates this controller only while a peripheral is on the cable |
| 395 | `XHCI_PRIMARY_INTERRUPT` | primary interrupt handler (calls original, then drains isochronous completions) | only interrupter 0 is wired to GIC SPI 133 on SM8750, so `isochronousInterrupt` completions must be drained on this work loop |
| 419 | `XHCI_READ64` | 64-bit register read: two 32-bit loads, low half first | symmetry with the write; the controller does not promise to answer one 8-byte access |
| 421 | `XHCI_WRITE64` | 64-bit register write: high half first, each store followed by a barrier | Linux's `write-64-hi-lo-quirk`, which every DWC3 host carries. In this collection the base class's 64-bit write reaches a **4-byte** helper, so a ring above 4 GiB would be latched with half an address. `regOr64` / `regAnd64` dispatch through slots 419 and 421, so these two fix them as well |

Everything else stays outside the class, in `drivers/soc/usb/host/Sm8750UsbHost`: the register window, the interrupt, the DWC3 role switch, the PHY, VBUS, the clocks, the SMMU route for stream `0x40`, and the halted and reset controller Apple's `start()` finds. Apple's generic ARM layer (`AppleUSBXHCIARM`) and its SoC leaves are deliberately not the base class: they want `AppleARMIODevice` resources, Apple's Type-C PHY, mapper and clock sessions, and they do not override the 64-bit accessors anyway.

- The base-class declarations are generated at build time by `drivers/soc/usb/host/tooling/k27/xhci-abi.py` from `drivers/soc/usb/host/data/usb-xhci/abi-26C62-mac17j.json` (slot numbers, PAC diversities and names; opaque private storage). Generated headers and thunks are build outputs, never committed.
- `Reg64.h` holds the two 64-bit accesses, templated on a register file, so the same code runs in the kext and in `tests/reg64_host.cpp` (`usb-host-xhci-reg64` in `tests/host-tests.toml`).
- The build (`tools/build-support/drivers.py` + `xhci-abi.py`) **fails closed on ABI drift**: the gate self-test (`usb-host-xhci-abi`), the host test, the collection check (SHA-256, all 427 slot targets and diversities, IA + address diversification, instance size `0xf88`), then the compiled object's own vtable slot by slot, allowing only slots `292`, `395`, `419`, and `421`.
- Linked by default on `piano` via `boards/piano/kc-modules.txt` (`Sm8750UsbHostStackA2` + `Sm8750XhciHost`). It matches nothing until `sm8750-usbhost=4 sm8750-usbhost-handoff=6 sm8750-usbhost-a2=1` (or `=6`) creates `Sm8750UsbHostNub`.

Sources and licences: `UPSTREAM`, `LICENSE` (BSD-2-Clause-Patent).
