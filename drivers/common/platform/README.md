<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# Common Platform Stand-Ins (`drivers/common/platform`)

Shared platform stand-in services linked into the `piano` kernel collection (`boards/piano/kc-modules.txt`).

## Modules

- `KeyStoreStandIn.cpp` — software-only `AppleKeyStore` stand-in (no Secure Enclave) serving:
  - System keybag (`bluetoothd`) and per-UID user keybags (`secd`, `applekeystored`).
  - Software SecureToken verifier/access-token ops (`aks_fv_*`).
  - macOS 27.3 (`26C62`) selector `142` (`com.apple.keystore.info`), selector `150`, device UUID query (`com.apple.keystore.device.uuid`, selector `23`), and selector `43` software NIST P-256/P-384 and Kyber/ML-KEM reference keys (`com.apple.keystore.access-keychain-keys` or `com.apple.keystore.sik.access`; hardware attestation ops rejected).
  - See [SECURITY.en.md](../../../SECURITY.en.md) for the exact threat model and entitlement rules.
- `UsbSpiMux.cpp` — `Sm8750UsbSpiMux`, sharing GICv3 SPI 133 (`kIntidDwc3 = 133 + 32 = 165`) between `Sm8750Dwc3` (device mode) and `Sm8750UsbHost` (host mode) with zero polling.
- `ARMPlatformStandIn.cpp` — platform interrupt/stand-in glue (`ARMPlatformStandIn.json`).
- `SepManagerStandIn.cpp` — minimal SEP manager stand-in.
- `UsbHostStandIn.cpp`, `UsbCableKeys.cpp` — USB host stand-in and cable-key helpers.
- `DiagnosticDataReadOnly.cpp` — read-only diagnostic/syscfg data exposure.

## Host Tests

Registered in `tests/host-tests.toml`: `read-only-syscfg`, `platform-keystore`, `platform-usb-spi-mux`.

See [docs/ARCHITECTURE.en.md](../../../docs/ARCHITECTURE.en.md) and [SECURITY.en.md](../../../SECURITY.en.md).
