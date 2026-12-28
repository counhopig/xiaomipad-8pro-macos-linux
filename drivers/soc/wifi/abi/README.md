<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# IO80211Family / IOSkywalkFamily ABI of One Kernel Collection

`26C62-mac17j.json` records provenance, class ABI and linked symbols for Sm8750AirLink. Apple80211 events live in source headers.

The build checks the Controller, Interface, Infra and TX packet pool subclasses and resolves their imports together.

| Field | Value |
| --- | --- |
| Kernel collection | macOS **27.3** build **26C62**, `kernelcache.release.mac17j` |
| Collection SHA-256 | `7e467fe71f477b9ccdb9aa6381f0531cf604d407d7df9cbdf69d4e95937b109e` |
| `IO80211Controller` | `com.apple.iokit.IO80211Family` `1200.13.1`, instance size `0x128` (296 B), **471** slots (base 400), **12** pure virtuals |
| `IO80211SkywalkInterface` | `com.apple.iokit.IO80211Family` `1200.13.1`, instance size `0x128` (296 B), **475** slots (base 364), 0 pure virtuals |
| `IO80211VirtualInterface` | `com.apple.iokit.IO80211Family` `1200.13.1`, instance size `0x130` (304 B), **521** slots (base 475), **1** pure virtual (slot 504 `setMacAddress`); `enable` = slot 272 (`0xa4ed`), `disable` = slot 273 (`0xf2f6`, inherited from `IO80211SkywalkInterface`), `configureIfnet` = slot 492 (`0x11b5`) |
| `IO80211AWDLProtocol` | `com.apple.iokit.IO80211Family` `1200.13.1`, instance size `0x130` (304 B), **585** slots (base 521), **65** pure virtuals (slot 504 + slots 521–584) |
| `IO80211InfraInterface` | `com.apple.iokit.IO80211Family` `1200.13.1`, instance size `0x130` (304 B), **484** slots (base 475), **1** pure virtual (slot 483 `setMacAddress(mloAddrArray &)`) |
| `IO80211InfraProtocol` | `com.apple.iokit.IO80211Family` `1200.13.1`, instance size `0x130` (304 B), **690** slots (base 484), **206** new `pure_slots` (slots 484–689) + inherited slot 483 = **207** `pure_slot_indices` |
| `IOSkywalkPacketBufferPool` | `com.apple.iokit.IOSkywalkFamily`, instance size `0xc0` (192 B), **55** slots (base 39), 0 pure virtuals; `allocatePacket(IOSkywalkPacket**, unsigned int)` = slot 41 (`0xdfd1`) |
| Linked symbols | 73 pinned addresses across `com.apple.kernel`, `IO80211Family`, `IOSkywalkFamily`, `corecapture` |

In the 26C62 collection, slot 293 of both IO80211SkywalkInterface and IO80211InfraProtocol
targets `IOSkywalkNetworkInterface::getBSDInterface() const` at `0xfffffe000ae887f4`
(diversity `0xe8e7`). The shadow lends en0 to the non-virtual
`IO80211SkywalkInterface::getBSDName()` at `0xfffffe000a683b24` during naming only.
The Skywalk queues object is checked for the packet pool override during import verification.

## Build-Time Gates (`drivers/soc/wifi/tooling/awdl-abi.py`)

- `awdl-abi.py header [--abi DATA.json] --out DIR`: generates `AppleController26C62.h`, `AppleAwdlProtocol26C62.h`, `AppleInfraProtocol26C62.h`, and `ApplePacketPool26C62.h` from the pinned manifest.
- `awdl-abi.py check-kc [--abi DATA.json] KC.bin`: refuses any kernel collection whose SHA-256, `OSMetaClass` instance sizes, or vtable slots (counts, symbols, `IA + addr` PAC diversities) of any of the eleven classes differ from `26C62-mac17j.json`.
- `awdl-abi.py check-object [--abi DATA.json] --class Sm8750AirLinkController|Sm8750AirLinkInterface|Sm8750AirLinkInfra|Sm8750SkywalkPacketPool OBJECT.o`: parses Mach-O arm64e `ARM64_RELOC_AUTHENTICATED_POINTER` relocations and verifies exact slot count (471, 585, 690, or 55), every 16-bit PAC diversity, zero `___cxa_pure_virtual` residue, exact allowlisted overrides (including `enable`/`disable` slots 272/273 and `configureIfnet` slot 492 on `Sm8750AirLinkInterface`, and `allocatePacket` slot 41 on `Sm8750SkywalkPacketPool`), and exact Apple targets in every inherited slot (including slot 16 `__ZN15OSMetaClassBase8DispatchE5IORPC` after `llvm-objcopy --redefine-sym`).
- The import check uses the replacement kernel, pinned base collection before `route-ir0` and four compiled objects. From the checkout root after a matching source build, set `OUT` to its output directory.

```sh
obj="$OUT/native-kexts/Sm8750AirLink"
python3 drivers/soc/wifi/tooling/awdl-abi.py check-imports \
  --descriptor drivers/soc/wifi/Sm8750AirLink.json \
  --kernel "$OUT/builder/out/k27/kernel.macho" "$OUT/driver-inputs/desktop_collection.bin" \
  "$obj/Sm8750AirLinkController.o" "$obj/Sm8750AirLinkInterface.o" \
  "$obj/Sm8750AirLinkInfra.o" "$obj/Sm8750SkywalkQueues.o"
```
- `awdl-abi.py self-test [--abi DATA.json]`: offline synthetic regression test verifying the gates accept valid 471/585/690/55-slot subclasses and refuse drifted PAC diversities, extra/missing slots, pure-virtual residue, stolen overrides, wrong keys/relocations, un-rebound slot 16, and changed KC SHA-256.

**Never carry slot numbers across macOS seeds.** Rebuild `26C62-mac17j.json` for a new donor collection; the gates are designed to fail loudly if the collection changes.
