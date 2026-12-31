# Sm8750Policy on Xiaomi Pad 8 Pro

The policy observes PianoKeyboard (cover, hall and GPIO95), IOPMPowerSource, NativeGopDisplay,
the kernel sleep and wake settings, and macOS Low Power Mode. It sends the resulting
decisions to IOPMrootDomain, Sm8750Thermal and Sm8750Gpu.

The `sm8750-policy` boot argument selects logging (1) or action (2). Without it the policy
is inactive. Cover handling also requires `sm8750-policy-lid=1` and `piano-keyboard-lid=0`.
Read kernel sleep settings first. Only a permission failure permits boot-argument fallback, defaulting to power key only. Missing settings yield `absent`. Other errors yield `unreadable`. Desktop selects wake mask `0x3` (power key and cover).
A keyboard may wake the display while the system is awake.

See `boards/piano/kc-modules.txt` for the selected drivers, `tests/host-tests.toml` for
the host checks and `UPSTREAM` for the original sources.
