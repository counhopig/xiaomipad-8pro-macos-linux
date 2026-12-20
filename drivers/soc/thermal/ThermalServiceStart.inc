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

extern "C" void sm8750_cpu_input_boost(void) { boostInputNow(); }

IOReturn Sm8750Thermal::callPlatformFunction(const OSSymbol *name, bool wait, void *p1, void *p2, void *p3, void *p4) {
    // Piano touch and keyboard send a notification. The governor owns both floors and their duration.
    if (name && name->isEqualTo("sm8750-perf-input")) {
        sm8750_cpu_input_boost();
        return kIOReturnSuccess;
    }
    return IOService::callPlatformFunction(name, wait, p1, p2, p3, p4);
}
