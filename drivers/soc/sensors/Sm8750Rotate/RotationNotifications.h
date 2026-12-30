// SPDX-License-Identifier: BSD-2-Clause-Patent
// Adapted from yzddmr6/onepluspad-2pro-macos PR #1128 (f63120b93b).
// The daemon supplies IOKit, CoreFoundation and updateInputs. Host tests substitute a fake run loop.
#ifndef ROTATION_NOTIFICATIONS_H
#define ROTATION_NOTIFICATIONS_H

static io_connect_t gRootPower;
static void updateInputs(void);

static void serviceChanged(int display, natural_t type)
{
    if (type == kIOMessageServicePropertyChange || type == kIOMessageServiceIsTerminated ||
        (display && type == kIOMessageDeviceHasPoweredOn)) updateInputs();
}

static void systemPower(void *ctx, io_service_t service, natural_t type, void *argument)
{
    (void)ctx;
    (void)service;
    if (type == kIOMessageCanSystemSleep || type == kIOMessageSystemWillSleep) {
        IOAllowPowerChange(gRootPower, (long)argument);
    } else if (type == kIOMessageSystemHasPoweredOn) {
        updateInputs();
    }
}

static void sessionUnlocked(CFNotificationCenterRef center, void *observer, CFNotificationName name, const void *object, CFDictionaryRef info)
{
    (void)center;
    (void)observer;
    (void)name;
    (void)object;
    (void)info;
    updateInputs();
}

#endif
