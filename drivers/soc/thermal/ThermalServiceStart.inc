// SPDX-License-Identifier: BSD-2-Clause-Patent
bool Sm8750Thermal::start(IOService *provider) {
    if (!IOService::start(provider) || !prepareHardware()) return false;
    if (fastSwitchReady) {
        registerPerfcontrol();
        taskDemand = true;
    }
    startPolling();
    return true;
}

IOReturn Sm8750Thermal::callPlatformFunction(const OSSymbol *name, bool wait, void *p1, void *p2, void *p3, void *p4) {
    // Piano touch and keyboard send a notification. The governor owns both floors and their duration.
    if (name && name->isEqualTo("sm8750-perf-input")) {
        // PianoPerfInput.h sources: touch, keyboard, pointer and buttons.
        const uintptr_t source = uintptr_t(p1);
        if (source >= 1 && source <= 4) boostInputNow(unsigned(source - 1));
        return kIOReturnSuccess;
    }
    // Sm8750Policy's power profile: 1 with macOS Low Power Mode, 0 or 2 without. The next poll applies it.
    if (name && name->isEqualTo("sm8750-thermal-profile")) {
        const uintptr_t mode = uintptr_t(p1);
        if (mode > 2) return kIOReturnBadArgument;
        const bool on = mode == 1;
        if (__atomic_exchange_n(&lowPower, on, __ATOMIC_RELAXED) != on) {
            if (on) IOLog("Sm8750Thermal: Low Power Mode on: CPU ceiling %u kHz, or cap*_khz if lower\n", governor::kLowPowerCapKhz);
            else IOLog("Sm8750Thermal: Low Power Mode off: CPU ceiling cap*_khz\n");
        }
        setProperty("low-power-mode", on);
        return kIOReturnSuccess;
    }
    return IOService::callPlatformFunction(name, wait, p1, p2, p3, p4);
}
