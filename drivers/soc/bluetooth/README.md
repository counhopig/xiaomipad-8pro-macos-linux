<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# Sm8750Bluetooth (`drivers/soc/bluetooth`)

WCN7860 Bluetooth reads the stock `bluetooth_a` partition with `bluetooth_b` fallback.
The installer collects only from `bluetooth_a`. Collection and the driver
limit `gngbtnv20.b2e` to 16,384 bytes. On the keyless `OS4.0.6.0.XPYCN`
desktop the H4 radio registered. Device pairing and Bluetooth audio
streaming remain unverified on hardware.

The 0.11.0 AirDrop transfers were upstream results. AWDL code, a Wi-Fi link and Bluetooth H4 registration cannot establish transfer success. End-to-end AirDrop, Bluetooth pairing and audio on `piano` remain unverified. CSOT and Global hardware each need separate qualification.

## Role

- Brings up UART14 (`GeniUart.h`) and `PM8550VE_F` GPIO3 (`BT_EN`), sharing WCN rails with `Sm8750Wifi` (`BtRpmh.h`).
- Download `gngbtfw20` and board-specific NVM (piano 0x2e, `gngbtnv20.b2e`) and present H4 transport via `PianoBtHciShim.h` and `QbtTty.c`.
- Uses GENI UART RX watermark `rx.depth / 2` (`uartUp` and `uartResume` in `BtBringup.h`) and backpressure-gated TX kicks to reduce UART IRQs and idle wakeups.

## Boot Arguments & Defaults

| Boot arg | Default | Purpose |
| --- | --- | --- |
| `sm8750-bt` | `1` (desktop via `tools/build`; `0` off) | Enable Bluetooth driver |
| `sm8750-bt-nvm-bid` | piano 0x2e | Override 16-bit NVM board ID |
| `sm8750-wifi` | checked | Delays bring-up (`2` seconds, `readArgs` and `Sm8750Bluetooth::run` in `Sm8750Bluetooth.cpp`) and coordinates shared WCN rails when Wi-Fi is active |

## Key Files

- `Sm8750Bluetooth.cpp`, `BtBringup.h`, `BtRpmh.h`, `BtWorkerLifecycle.h` — kext lifecycle and power sequencing.
- `GeniUart.h`, `PianoBtUartIrq.h`, `PianoBtHciShim.h`, `Sm8750BtTtyState.h`, `QbtTty.c`, `HciH4.h`, `QcaCodec.h`, `qbt_transport.h` — UART, H4 shim, and TTY transport.
- `BtFirmware.c`, `BtFirmware.h`, `Address.h`, `BtHw.h` — firmware loading and BD_ADDR derivation.

## Host Tests

Registered in `tests/host-tests.toml`: `bluetooth-hci-shim`, `bluetooth-h4-att-mtu-replay`, `bluetooth-h4-decoder-replay`, `bluetooth-uart-irq`, `bluetooth-worker-lifecycle`, `bluetooth-qbt-detach`, `bluetooth-nvm`, `bluetooth-host`, `bluetooth-sleep-resume`, `bluetooth-bringup`.

See [docs/ARCHITECTURE.en.md](../../../docs/ARCHITECTURE.en.md) for system context.
