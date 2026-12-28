# The AppleUSBXHCI ABI of one kernel collection (data only)

`abi-26C62-mac17j.json` is what `Sm8750XhciHost` (`drivers/soc/usb/host/Sm8750XhciHost/`, path **A2**) needs in
order to be a direct subclass of the generic Apple xHCI driver of **one** kernel collection: the class's 427 virtual slots with the
PAC diversity and the symbol each slot must reach, the instance size `0xf88`, synthetic declarations for the private slots, and the
**four** slots the subclass implements. It holds **numbers and names only**: no Apple code, no Apple bytes, no Apple field layout.
Nothing generated from it is committed either — the declaration header `OriginalUsbXhciABI.h` is a build output, never committed.

| Field | Value |
|---|---|
| Class / fileset | `AppleUSBXHCI` / `com.apple.driver.usb.AppleUSBXHCI` 1.2 |
| Kernel collection | macOS **27.3** build **26C62**, `kernelcache.release.mac17j` (decompressed) |
| Collection SHA-256 | `7e467fe71f477b9ccdb9aa6381f0531cf604d407d7df9cbdf69d4e95937b109e` |
| Slots / instance size | 427 / `0xf88`; IOService prefix 272 slots; no pure virtual slot |
| Overridden slots | **292** desired power state (`XHCI_DESIRED_POWER`, diversity `0x4c77`), **395** primary interrupt (`XHCI_PRIMARY_INTERRUPT`, `0x4133`), **419** 64-bit register read (`XHCI_READ64`, `0xe26f`), **421** 64-bit register write (`XHCI_WRITE64`, `0x6089`) |

## Provenance

The slot roles, the synthetic declaration names and the original bindings come from the reviewed fixture
`scripts/usb-xhci-26C5035r.json` of **UniXNU-sheng** (`unixnu-research/UniXNU-sheng`, `main`
`00ba90984e831e4c6ce30ec3d8a56e6434e9f1af`, SHA-256 `c6d7ad3855b213b794b11f5a6efc4922cc957cf6285e000ad69dac7ab661946b`,
BSD-2-Clause-Patent). That fixture pins the 27.3 beta collection (26C5035r) the data was first made for.

Everything in this file was then **re-derived from the 26C62 collection** and compared with that fixture: all 427 slot targets (as symbol names), all 427 PAC
diversities, the signing key (IA) and address diversification of every entry, and the instance size the class's `OSMetaClass`
constructor passes are the same in both builds; only the addresses moved. `drivers/soc/usb/host/tooling/k27/xhci-abi.py check-kc` repeats the read at
every build. The `slots` column with the symbol names is ours, from that read.

## How it is used, and what refuses a change

Host tests run separately. The source build checks the pinned base collection before `route-ir0`, generates the ABI header, compiles the subclass and assembles its thunks. From the checkout root, set `OUT` to the matching build output directory and run the following checks. Inside the container, `INPUTS` denotes `/build/driver-inputs`.

```sh
abi=drivers/soc/usb/host/tooling/k27/xhci-abi.py
obj="$OUT/native-kexts/Sm8750XhciHost"
python3 "$abi" check-kc "$OUT/driver-inputs/desktop_collection.bin"
python3 "$abi" check-object "$obj/Sm8750XhciHost.o" --thunks "$obj/xhci-thunks.o"
python3 "$abi" check-imports "$OUT/driver-inputs/desktop_collection.bin" \
  --objects "$obj/Sm8750XhciHost.o" "$obj/xhci-thunks.o" \
  --descriptor drivers/soc/usb/host/Sm8750XhciHost.json
```

The default controller class is AppleUSBXHCI. The subclass needs
`sm8750-usbhost-a2=1` for standalone 6 or for levels 3/4 with handoff 6.

## Every transfer event on interrupter 0

SM8750's DWC_usb31 reports 3 interrupters, but only interrupter 0 has a wire to the GIC (SPI 133; `sm8750.dtsi` gives the core no
other xHCI line). `AppleUSBXHCIRequest::prepare`, `AppleUSBXHCISparseRequest::prepare` and
`AppleUSBXHCIIsochronousRequest::prepare` write interrupter 1 (control, bulk, interrupt, streams) and 2 (isochronous) into every TRB
as literals, so their completion events land on rings nothing signals and advance only through the transfer timeout. Linux targets
every TRB at interrupter 0, and Apple's primary handler dispatches a transfer event exactly as the secondary ones do.

`xhci-abi.py route-ir0 KC OUT` (run by `tools/build-support/collection.py` before the link) copies the pinned collection with those
literals set to 0. It finds them by instruction pattern in the three functions (`MOVZ`/`MOVK #1<<6|#2<<6, LSL #16` and
`ORR #1<<22|#1<<23` for dword 2 bits 31:22; the literal `w3` of every `addTD` call, located through `AppleUSBXHCIRequest`'s vtable
entry for `addTD`). `interrupter_routing` records how many of each the 26C62 build has per function and the SHA-256 of
`AppleUSBXHCI`'s `__TEXT_EXEC` after the change; any other collection, count or result is refused.

**Never carry the slot numbers to another collection.** A new seed or a new macOS build needs a fixture rebuilt for it; the gate
exists to make that failure loud.
