// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <libkern/c++/OSDictionary.h>
#include <cstring>

using SInt32 = int32_t;
#define OSDeclareDefaultStructors(name)
#define OSDefineMetaClassAndStructors(name, base)
#define OSDynamicCast(type, instance) dynamic_cast<type *>(instance)

struct IOService {
    bool canStart = true, canPublish = true, registered = false;
    std::map<std::string, uint32_t> snapshot;
    virtual ~IOService() = default;
    virtual IOService *probe(IOService *, SInt32 *) { return this; }
    virtual bool start(IOService *) { return canStart; }
    bool setProperty(const char *key, OSDictionary *value) {
        assert(!strcmp(key, "BootIRSurvey") && snapshot.empty());
        if (!canPublish) return false;
        snapshot = value->values;
        return true;
    }
    void registerService() { registered = true; }
};
