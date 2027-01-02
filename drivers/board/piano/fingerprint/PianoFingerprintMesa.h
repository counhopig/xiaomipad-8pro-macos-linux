// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <Sm8750Bio.h>

namespace pianofp {
// macOS 27.3 (26C62) DeviceTree.k114cap.im4p /arm-io/spi2/mesa discovery properties.
inline IORegistryEntry *publishMesa(const char *args) {
    if (!sm8750bio::native(args)) return nullptr;
    if (auto *existing = IORegistryEntry::fromPath("/arm-io/mesa", gIODTPlane)) {
        existing->release();
        return nullptr;
    }
    auto *parent = IORegistryEntry::fromPath("/arm-io", gIODTPlane);
    if (!parent) return nullptr;
    auto *node = new IORegistryEntry;
    if (node && node->init()) {
        char name[] = "mesa";
        char deviceType[] = "mesa";
        char compatible[] = "biosensor,mesa";
        uint8_t mesaType[4] = {1u, 0u, 0u, 0u};
        char sensorId[4] = {'V', '3', '\0', '\0'};
        // Set both default (gIONameKey) and IODeviceTree plane names so
        // IORegistryEntryGetName (used by libMobileGestalt) and
        // IORegistryEntry::fromPath("/arm-io/mesa", gIODTPlane) both resolve "mesa".
        node->setName("mesa", nullptr);
        node->setName("mesa", gIODTPlane);
        const bool propsOk =
            node->setProperty("name", name, sizeof(name)) &&
            node->setProperty("device_type", deviceType, sizeof(deviceType)) &&
            node->setProperty("compatible", compatible, sizeof(compatible)) &&
            node->setProperty("mesaType", mesaType, sizeof(mesaType)) &&
            node->setProperty("sensor-id", sensorId, sizeof(sensorId));
        if (propsOk && node->attachToParent(parent, gIODTPlane)) {
            parent->release();
            return node;
        }
    }
    parent->release();
    if (node) node->release();
    return nullptr;
}

inline void detachMesa(IORegistryEntry *&node) {
    if (!node) return;
    node->detachAbove(gIODTPlane);
    node->release();
    node = nullptr;
}
} // namespace pianofp
