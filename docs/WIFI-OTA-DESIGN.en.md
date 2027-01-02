<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# Wi-Fi / SSH ESP OTA contract

[中文](WIFI-OTA-DESIGN.md) · [Build guide](BUILD.en.md) · [Architecture](ARCHITECTURE.en.md)

**`write_provider` remains `unsupported`. `DarwinLoader.c` keeps `trial = NULL` until all mandatory hardware proofs below are complete.**
This Phase 2 contract governs both gates on Piano (SM8750). Diagnostics grant no write or trial authority.
Any missing, malformed, stale, conflicting or unverified input blocks staging. Keep unknown values unknown.

## Who can assert what

`tools/piano-wifi-update` uses pinned SSH for transport. A remote snapshot can be replayed.
Under `userland/esp-update/`, `plan.py` checks exact manifest and receipt bytes against separate pinned release and installer keys.
The caller supplies independent pins and a generation floor. Neither signed document proves current device state.
`PianoBootMailbox.cpp` exports guards and raw observations through `ota-status`. It supplies none of the six live claims marked **missing**.

Claim | Producer | Consumer and refusal
---|---|---
`target`|Release manifest and installed board identity via mailbox (**missing**)|`preflight.py` requires both to equal `piano`.
`abi`|Release manifest and installed runtime ABI via mailbox (**missing**)|`preflight.py` requires both to equal `arm64e`.
`root_code_sha256`|Release, installer receipt, installed identity (**missing**) and `dpc_probe` reading ESP `VERSION`|`receipt.py`, preflight and plan require equality. Trial snapshot requires an independent install root pin.
`generation`|Release candidate, installer receipt and live installed counter (**missing**)|Receipt and plan require 1 ≤ trusted floor ≤ receipt = live < candidate < 2⁶⁴. Selector also rejects reuse.
`known_good`|Installer acknowledgment and live confirmation of this installation (**missing**)|Receipt parser and preflight each require literal true. Guard counters cannot substitute.
`recovery_ready`|Live recovery verifier via mailbox (**missing**)|Preflight requires literal true. A compatible PREV probe alone cannot certify recovery.
`esp_uuid`|Loader volume, installer receipt, independent pin and full GPT|Require the same nonzero canonical `esp_partition_uuid` throughout. Mixed byte orders block planning. Reject standalone images.
`loaded_sha256`|`DarwinMeasure` hashes loaded bytes|`receipt.py` requires installed primary, valid digest and length matching `active_sha256` and `active_bytes`.
`prev_sha256`|`DarwinMeasurePrev` streams PREV independently|`receipt.py` requires compatible probe 3 and receipt digest and byte count. Reject reused loaded data or missing second record.
`write_provider`|`preflight.py` constant and `boot-switch` status|Preflight and receipt checks accept only `unsupported` for diagnostics. Plan always returns `can_stage=false`.

The installed `VERSION` under Application Support must also match the manifest version and commit in preflight.
Capture raw `mailbox_v1` before and after verification. Require identical typed status and both evidence records.
Require healthy guards, zero attempts and selector, no NEXT event, PREV latch, trial, trial ACK or fastboot.
Require valid power readings both times, with PD online or charge ≥30%. Matching captures cannot prove freshness.

## Bind the boot volume

`boot/darwin/DarwinEvidence.h` checks the actual EFI handle, GPT system flag, ESP type and `macos_esp` name.
Require valid boot evidence, source 1 (installed primary) and the UUID-present bit. Wire validation alone is insufficient.
`drivers/soc/ufs/EspNextLayout.h` checks the last LBA and ESP start and size against pins. It converts the GPT partition GUID to the canonical order used by `DarwinEvidence.h` and compares it with an independent UUID pin.
Only `userland/esp-update/next_layout.py` still emits raw `uid.hex()`. Convert raw GPT bytes once by reversing the first 4, 2 and 2 bytes separately. Leave the last eight unchanged. Never swap canonical bytes again.

```text
GPT       33221100554477668899aabbccddeeff
EFI       00112233445566778899aabbccddeeff
UUID      00112233-4455-6677-8899-aabbccddeeff
```

`plan.py` compares hex strings directly. Mixed orders block the join. Never try both orders or infer the LUN from a UUID.

## Storage authority

The current `NativeUfs.cpp` data window belongs to the `macos` store. Never expand `gAllowedData` or reuse that window.
A probe may return diagnostics only. Expose no raw blocks, arbitrary LUN/LBA, data-out, UNMAP or flush.
Permanently exclude these regions from OTA writes, including during recovery and interrupted operations.

- Both GPT headers and entry arrays, FAT metadata including boot regions, FSInfo, both FATs and directories.
- Primary `BOOT.BIN`, `BOOT.PREV.BIN`, `UniXNU.efi` and all other files except the exact NEXT extent.
- Android slots, the `macos` store, `macos_nvram` and PMIC SDAM.

Only a future provider may own the preallocated `EFI/DARWIN/BOOT.NEXT.BIN` extent and two dedicated record blocks.
Require matching, clean FAT mirrors, unique paths, valid aliases and chains, no loops, cross-links or orphan inbound links.
NEXT must be contiguous, nonempty, 4096-byte aligned and exactly the expected size. Exclude cluster slack.
Preserve space for primary and PREV up to 240 MiB each plus a directory cluster, accounting for existing allocations.

For initial provisioning, `EspNextLayout.h` already checks that A and B are distinct absolute 4 KiB LBAs in the ESP reserved region. Both host validators check for overlap and read each block.
For each, require `3 <= LBA - esp_start < BPB_RsvdSecCnt`. Exclude FSInfo, backup through backup+2 and backup+FSInfo.
Both validators reject any nonzero byte in either block. Zeros and fixture addresses confer no ownership. A future installer must permanently reserve and independently pin both blocks on the live ESP.
After provisioning, require the defined record state and retained ownership. Never reclaim unknown contents as empty.

## Payload framing remains unresolved

Preflight hashes the exact signed length through EOF (1 byte to 240 MiB). Layout verifies allocation only.
Plan rejects unequal payload and container lengths. Equal lengths still require a valid bundle header and component bounds.
Before staging, specify signed coverage, padding and trailer rules, exact readback and loader acceptance together.
Never truncate, synthesize padding or append an implicit digest to make an image fit.

## One trial across restarts

`firmware/boot-manager/BootHandoff.h` defines the following protocol. The selector is independent of replayable media.

1. Verify the signed manifest and immutable, structurally valid NEXT against length, SHA-256 and the installed root pin.
2. Serialize `reserve` with no pending trial. Durably raise the floor to a strictly greater generation.
3. Write identical canonical 96-byte little-endian ARMED records to A and B, flushing each. Reread both after the last flush.
4. Only on exact agreement atomically `publish` the pinned manifest once for that reservation.
5. Preboot `take` must durably revoke publication before returning the manifest or reading either copy.
6. Verify both ARMED copies and a fresh immutable NEXT snapshot. Write, flush and reread both CONSUMED copies as above.
7. Only then hand off that exact buffer and length once. Keep the buffer immutable through handoff.

A lost reply never undoes a commit. After reset or power loss, an unpublished reservation burns its generation.
A committed publication survives for one take. A committed take spends it even on lost reply, short read or later failure.
On uncertainty skip NEXT and retain normal primary/PREV policy. Never reconstruct publication from A/B.
Restoring all ordinary media including old NEXT and both valid ARMED copies cannot lower the floor or revive a spent trial.
A restored mismatch after take consumes the ticket. CRCs and matching replicas cannot detect joint replay.

## Mandatory SM8750 evidence

Both proofs require traces on the target board. Host fixtures and restart models establish policy only.

### Isolated live storage ownership

- Independently measure LUN0 capacity, last LBA and 4096-byte sectors. Check READ(10) bounds and installer pins.
- Trace reads confined to pinned GPT and validated ESP bounds. Verify reciprocal GPTs, CRCs, identical tables and disjoint partitions.
- Bind the boot volume, store geometry, NEXT and both reservations. Prove no competing firmware, mount or I/O owner throughout.
- Recheck before publication. Show refusal on busy or unknown ownership, change, sleep, reset, timeout or I/O error.
- Demonstrate zero probe mutations, independent block durability across cuts and unchanged protected ranges.

### Rollback-resistant durable selector

- Demonstrate provisioned, authenticated access shared by the authorized updater and preboot consumer, independent of ordinary UFS restore.
- Test serialization, atomic commits and lost replies at reserve, publish and take, including cuts around each record flush.
- Exercise warm reset, total rail loss and full-media restore. Record monotonic floors, at most one handoff and later higher-generation success.
- SDAM guards, DRAM, ordinary UFS and OS selection lack this proof. `drivers/soc/ufs/UfsRpmbSession.h` adds only a default-off (`native-ufs-rpmb-ro=0`) read-only LU `0xC4` session boundary and slot escrow state machine with pure-state host tests and no write authority; a provisioned rollback-resistant RPMB or firmware service remains unverified on hardware.
