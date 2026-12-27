// SPDX-License-Identifier: BSD-2-Clause-Patent
// The sensor services of PianoPower and Sm8750Thermal: what a client finds, the events they return, and a failed start.
#include "hid_sensor_fixture.h"
#include "PowerHidSensor.h"
#include "Sm8750ThermalHid.h"
#include <string.h>

static struct { uint32_t type, powerType; IOFixed value; } last;

IOHIDEvent *IOHIDEvent::temperatureEvent(AbsoluteTime, IOFixed value, IOOptionBits) {
    last = {kIOHIDEventTypeTemperature, 0, value};
    return new IOHIDEvent();
}
IOHIDEvent *IOHIDEvent::powerEvent(AbsoluteTime, int64_t value, IOHIDPowerType powerType, IOHIDPowerSubType subType, IOOptionBits) {
    assert(subType == 0);
    last = {kIOHIDEventTypePower, powerType, IOFixed(value)};
    return new IOHIDEvent();
}

struct Expect {
    const char *product, *key;
    uint32_t page, usage, type, powerType;
    struct { int64_t raw; IOFixed value; } readings[2];
};

static bool returns(IOHIDEvent *event, const Expect &e, IOFixed value) {
    if (!event) return false;
    event->release();
    return last.type == e.type && last.powerType == e.powerType && last.value == value;
}

template <class Service, unsigned N> static void check(const sm8750_hid::Sensor (&sensors)[N], const Expect (&expect)[N]) {
    const int objects = host::objects;
    {
        IOService owner;
        sm8750_hid::publish<Service>(&owner, sensors);
        assert(owner.clients.size() == N);
        for (unsigned i = 0; i < N; ++i) {
            const Expect &e = expect[i];
            auto *service = static_cast<IOHIDEventService *>(owner.clients[i]);
            assert(!strcmp(service->getProduct()->getCStringNoCopy(), e.product));
            assert(service->getPrimaryUsagePage() == e.page && service->getPrimaryUsage() == e.usage);
            assert(service->getProperty("Built-In") == kOSBooleanTrue && service->getProperty("HIDServiceSupport") == kOSBooleanTrue);
            assert(!service->copyEvent(e.type, nullptr, 0));
            for (const auto &r : e.readings) {
                OSNumber *number = new OSNumber(uint64_t(r.raw));
                owner.setProperty(e.key, number);
                number->release();
                assert(returns(service->copyEvent(e.type, nullptr, 0), e, r.value));
                assert(returns(service->copyMatchingEvent(nullptr), e, r.value));
                assert(!service->copyEvent(e.type == 15 ? 25 : 15, nullptr, 0));
            }
            owner.removeProperty(e.key);
            assert(!service->copyEvent(e.type, nullptr, 0) && !service->copyMatchingEvent(nullptr));
        }
    }
    assert(host::objects == objects);
}

static void thermalSampleLoss() {
    IOService owner;
    using namespace sm8750thermal;
    sm8750_hid::publish<Sm8750ThermalHidService>(&owner, kThermalHidSensors);
    int peaks[3] = {};
    for (int sample : {407, kNoTsensSample, -50}) {
        for (unsigned i = 0; i < 3; ++i) {
            if (updateThermalPeak(&owner, i, sample, peaks[i]))
                owner.setProperty(kThermalHidSensors[i].key, uint64_t(uint32_t(peaks[i])), 32);
            assert(peaks[i] == (sample == kNoTsensSample ? 407 : sample));
            auto *service = static_cast<IOHIDEventService *>(owner.clients.at(i));
            auto *event = service->copyMatchingEvent(nullptr);
            if (sample == kNoTsensSample) {
                assert(!event && !owner.getProperty(kThermalHidSensors[i].key));
                assert(!service->copyEvent(kIOHIDEventTypeTemperature, nullptr, 0));
            } else {
                assert(event && last.value == (sample == 407 ? 2667315 : -327680));
                event->release();
            }
        }
    }
}

static void batteryRestart() {
    IOService owner;
    sm8750_hid::publish<PowerHidService>(&owner, sm8750power::kBatteryHidSensors);
    PbmState sample{};
    sample.value[PbmTemperature] = 2800;
    sample.value[PbmVoltage] = 3889000;
    for (int sign : {-1, 1}) {
        sample.value[PbmCurrent] = -sign * 1423000;
        sm8750power::updateBatteryHid(&owner, &sample);
        const IOFixed values[] = {1835008, sign * 93258, 254870};
        for (unsigned i = 0; i < 3; ++i) {
            auto *event = static_cast<IOHIDEventService *>(owner.clients.at(i))->copyMatchingEvent(nullptr);
            assert(event && last.value == values[i]);
            event->release();
        }
        sm8750power::updateBatteryHid(&owner, nullptr);
        for (auto *service : owner.clients)
            assert(!static_cast<IOHIDEventService *>(service)->copyMatchingEvent(nullptr));
    }
}

int main() {
    thermalSampleLoss();
    batteryRestart();
    // 16.16 fixed point of 40.7, 38.9, 37.3, -5, 28 and -0.5 C, 0.825 and -1.423 A, 3.889 and 4.5 V.
    check<Sm8750ThermalHidService>(sm8750thermal::kThermalHidSensors, {
        {"eACC MTR Temp Sensor0", "cpu0-temp-deci-c", 0xff00, 5, 15, 0, {{407, 2667315}, {-50, -327680}}},
        {"pACC MTR Temp Sensor0", "cpu1-temp-deci-c", 0xff00, 5, 15, 0, {{389, 2549350}, {-50, -327680}}},
        {"GPU MTR Temp Sensor0", "gpu-temp-deci-c", 0xff00, 5, 15, 0, {{373, 2444493}, {-50, -327680}}},
    });
    check<PowerHidService>(sm8750power::kBatteryHidSensors, {
        {"gas gauge battery", "PackTemperatureCentiC", 0xff00, 5, 15, 0, {{2800, 1835008}, {-50, -32768}}},
        {"Battery Current", "NetChargeCurrentUA", 0xff08, 2, 25, 1, {{825000, 54067}, {-1423000, -93258}}},
        {"Battery Voltage", "PackVoltageUV", 0xff08, 3, 25, 2, {{3889000, 254870}, {4500000, 294912}}},
    });

    // The one that does not attach or start leaves nothing behind, and the others are there.
    for (int *fail : {&host::attachFailAt, &host::startFailAt}) {
        const int objects = host::objects;
        host::attaches = host::starts = 0;
        *fail = 2;
        {
            IOService owner;
            sm8750_hid::publish<Sm8750ThermalHidService>(&owner, sm8750thermal::kThermalHidSensors);
            assert(owner.clients.size() == 2);
        }
        *fail = 0;
        assert(host::objects == objects);
    }
    puts("PASS HID sensor services");
}
