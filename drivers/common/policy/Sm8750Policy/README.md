# Sm8750Policy on Xiaomi Pad 8 Pro

The policy observes PianoKeyboard (cover, hall and GPIO95), Sm8750Power, NativeGopDisplay,
the kernel sleep and wake settings, and macOS Low Power Mode. It sends the resulting
decisions to IOPMrootDomain, Sm8750Thermal and Sm8750Gpu.

The `sm8750-policy` boot argument selects logging (1) or action (2). Without it the policy
is inactive. Cover handling also requires `sm8750-policy-lid=1` and `piano-keyboard-lid=0`.
The default wake mask `0x3` permits the power button and cover to wake the system.
A keyboard may wake the display while the system is awake.

See `boards/piano/kc-modules.txt` for the selected drivers, `tests/host-tests.toml` for
the host checks and `UPSTREAM` for the original sources.
