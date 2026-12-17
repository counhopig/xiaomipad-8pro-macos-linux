<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
[中文](README.md)

# Xiaomi Pad 8 Pro rear light

The kernel collection includes `Sm8750Torch`. The service stays disabled unless explicitly requested at boot.

* `sm8750-torch=1` reads the PM8550 identity, APID owner, configuration and faults via the SPMI observer. The driver never maps the write channel in this mode. A survey can identify the controller even when the lamp is off. Only a visual check can confirm light output.
* `sm8750-torch=2` enables the administrator control interface in [Sm8750TorchClient.h](Sm8750TorchClient.h) after board, owner, survey and power checks. Illumination requires a separate request. The software limits each uninterrupted interval to 300 seconds. Requests may shorten that time. Sleep and shutdown request immediate switch-off.

The [piano device tree](https://github.com/yzddmr6/linux-sm8750/blob/e87020348141086978e542fcd9661fbf4359e82a/arch/arm64/boot/dts/qcom/sm8750-xiaomi-piano.dts#L1211-L1224) wires channels 1 and 2 and limits continuous current to 100 mA total. The separate 400 mA photo pulse has a 300 ms limit and is not implemented here. Do not use that rating for torch mode.
