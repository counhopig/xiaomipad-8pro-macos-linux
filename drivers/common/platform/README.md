<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# Common Platform Stand-Ins (`drivers/common/platform`)

Shared platform stand-in services linked into the `piano` kernel collection (`boards/piano/kc-modules.txt`).

## Modules

- `KeyStoreStandIn.cpp` — software-only `AppleKeyStore` stand-in (no Secure Enclave) serving:
  - System keybag (`bluetoothd`) and per-UID user keybags (`secd`, `applekeystored`).
  - Device and session unlocks verify empty passwords against ShadowHash. For device unlock, a known nonempty password lets an empty wake probe fail early only when the UID and digest of salt, iteration count and entropy still match. A same-salt password reset therefore triggers fresh PBKDF2 verification.
  - Software SecureToken verifier/access-token ops (`aks_fv_*`, gated on `com.apple.keystore.filevault`, reporting volume-owner flag `1 << 12` for verifiers in selector 85, and recording type-1/type-10 credentials via `performCommandV3` in software `AppleCredentialManager` after verified `aks_fv_verify_user_opts` calls carrying a 16-byte ACM handle).
  - Selector 23 needs state or UUID capability plus bag resolution. Selector 142 needs info and 150 acknowledges without output. Selector 42 (`kSelVerifyPassword`, capability `kCapDeviceVerify = 1u << 10`) is always enabled, requires `com.apple.keystore.device.verify` for handle `0` or `<= -10`, verifies passwords purely with zero-wiped temporary buffers (no keybag unlock), and isolates 16 real-UID continuous-clock backoff slots from missing-record UIDs via a separate fallback bucket. Strictly when opt-in native mode (`piano-fp=1 piano-fp-native=1`) is active, the caller holds `com.apple.keystore.device.verify` (`allowEnrollGrant`, including user handles `>= 500`), the device bag is unlocked with no pending grace-period lock, UID matches `fSessionUid`, and `fSession` matches the pre-read snapshot, a nonempty selector 42 match refreshes the 30 s `fEnrollDeadline` and bumps `fSession` (cleared immediately on grace-period expiry, selector 15 password change, sleep `kOff`, and `pianoAksBioClear`). Selector 43 software keys require access-keychain-keys or sik.access. Device handle −6 specifically requires `com.apple.keystore.access-keychain-keys` (including wrap/unwrap selectors 10/11). Handles 0 and −3 select the caller’s bag for UID ≥500. No hardware attestation.
  - See [SECURITY.en.md](../../../SECURITY.en.md) for the exact threat model and entitlement rules.
  - Apple Account sign-in works. Find My Mac, FileVault and iCloud Advanced Data Protection remain unsupported. Software keybags and SecureToken cannot supply SEP-backed LocalPolicy or Device Owner Credentials. There is no persistent hardware NVRAM controller. The reserved `macos_nvram` partition provides none, and `piano-persist.sh` replays only selected variables from Data. App Store downloads and iCloud sync remain unverified.
- `UsbSpiMux.cpp` shares SPI 133 between gadget and host. The mux itself does not poll. Individual drivers have polling fallbacks.
- `ARMPlatformStandIn.cpp` — platform interrupt/stand-in glue (`ARMPlatformStandIn.json`).
- `SepManagerStandIn.cpp` — minimal SEP manager stand-in.
- `UsbHostStandIn.cpp`, `UsbCableKeys.cpp` — USB host stand-in and cable-key helpers.
- `DiagnosticDataReadOnly.cpp` — read-only diagnostic/syscfg data exposure.
- [WifiModuleVendor.cpp](WifiModuleVendor.cpp) registers the Wi-Fi personality that supplies the Qualcomm `vendor-id` queried by MobileGestalt for BlueTool.

## Host Tests

Registered in `tests/host-tests.toml`: `read-only-syscfg`, `platform-keystore`, `platform-usb-spi-mux`.

See [docs/ARCHITECTURE.en.md](../../../docs/ARCHITECTURE.en.md).
