<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
[中文](README.md)

# Xiaomi Pad 8 Pro rear light

Desktop builds on `piano` enable `sm8750-torch=2` by default in [`tools/build`](../../../tools/build) (the driver still skips probe if `sm8750-torch` is omitted). The boot argument selects the active level.

* `sm8750-torch=1` reads the PM8550 identity, APID owner, configuration and faults via the SPMI observer. The driver never maps the write channel in this mode. A survey can identify the controller even when the lamp is off. Only a visual check can confirm light output.
* `sm8750-torch=2` enables the [control interface](Sm8750TorchClient.h) after board, owner, survey and power checks (`setProperties` accepts root or the active GUI console user; no `sudo` required). Illumination requires a separate request. The software limits each uninterrupted interval to 300 seconds. Repeated requests can only shorten that interval. Sleep and shutdown request immediate switch-off.

The [piano device tree](https://github.com/yzddmr6/linux-sm8750/blob/e87020348141086978e542fcd9661fbf4359e82a/arch/arm64/boot/dts/qcom/sm8750-xiaomi-piano.dts#L1211-L1224) wires channels 1 and 2 and limits continuous torch current to 100 mA total (5 mA/ch steps). The separate photo flash pulse supports 25–400 mA (12.5 mA/ch steps, 10–300 ms in 10 ms hardware steps), always arms the PM8550 hardware safety timer with a mandatory 1 s cooldown, and cannot be used for continuous illumination. See the [torch CLI guide](../../../userland/torch/README.en.md) for queued requests, confirmation and BOE test coverage.
