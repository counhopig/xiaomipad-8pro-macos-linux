<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# Contribution examples

[中文](contributing-examples.md) · [Guide](../CONTRIBUTING.en.md)

## Patterns that were rewritten

These design questions and schematic counterexamples come from upstream history at `5491d946`. Local piano references below use `500a4b3a`. That historical commit is outside the ancestry of `1988ee6a`. Line numbers refer to the historical tree. Recheck the target revision, including the Bluetooth worker, before citing them. Examples imply no PR verdict, measurement or permission to operate hardware.

| Pitfall | What to check |
|---|---|
| Voting across SDAM bytes | Use `boards/piano/board.toml` and `PianoBootMailbox.cpp` to distinguish request, stage and trial fields. |
| Copying OnePlus UART retries | Check pad suppression and replay across lid and sleep transitions in `CoverPower.h:177–201`. |
| Generic waits | Inspect bit 15, votable branches and busy state for the distinct 2000/200 µs polls in `UfsSleepClocks.h:92–106,162–180`. |
| Guessing palm contact | For WN8030 report 0x19 check tip bit 0 then confidence mask 0x04 and preserve tap cancellation. See `Wn8030Piano.h:925–942`. |
| HEVC vendor exceptions | Test a failing bitstream feature. KC inclusion only proves linkage. |
| Permanent polling | UART14 SPI 461 in `Sm8750Bluetooth.cpp:1594–1611` uses a 1 ms fallback for missing IRQ, TX drain or RX backpressure. See `sleepInterruptibleMs(1)` in the current [`Sm8750Bluetooth::run()`](../drivers/soc/bluetooth/Sm8750Bluetooth.cpp). |
| New off-by-default switches | `native-ufs-gdsc-sleep` still defaults to 0. Justify new mechanisms with hardware conditions. |
| Placeholder compatibility | For a fictional ExampleDriver fix packaging at the producer and test supported updates. |
| Self-confirming config | Inject a fault and check observable behaviour. |
| Overclaiming | Report device, build, procedure, failures and sample count. |
| Duplicating tools | Use a register fixture and check which BusyBox applets actually ship. |
| Estimating reported values | `Bq27z561Gauge.h:208–241` and `PowerSourceMap.h` combine two gauges, taking minimum time to empty and maximum time to full while preserving unavailability. |

## Examples worth following

- `DiagnosticDataReadOnly.cpp:16–31` publishes SysCfg before service registration.
- Compare both sides of the contract in `firmware/boot-manager/UniXNULaunchDxe.c:101,301`.
- Verify SMMU SMR, snapshots and cleanup in `drivers/soc/video/tests/bringup_host.cpp:1581–1599`.
