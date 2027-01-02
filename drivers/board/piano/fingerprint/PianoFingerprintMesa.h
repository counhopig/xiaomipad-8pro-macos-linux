// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <Sm8750Bio.h>

namespace pianofp {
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
        node->setName("mesa", gIODTPlane);
        if (node->attachToParent(parent, gIODTPlane)) {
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
