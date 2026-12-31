// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef struct { unsigned builtIn, external, otherBuiltIn, otherExternal, piano; } DiagCameras;

static inline void diagCountCamera(DiagCameras *c, bool builtIn, unsigned mask, bool pattern) {
    if (builtIn) ++c->builtIn;
    else ++c->external;
    c->piano |= mask;
    if (mask || pattern) return;
    if (builtIn) ++c->otherBuiltIn;
    else ++c->otherExternal;
}

#ifdef __OBJC__
#include "../camera-extension/Devices.h"

static inline unsigned pianoCameraMask(NSString *uid) {
    if ([uid isEqual:PIANO_FRONT_ID]) return 1;
    if ([uid isEqual:PIANO_REAR_ID]) return 2;
    return 0;
}

static inline NSMutableDictionary *diagCameraMetrics(DiagCameras c) {
    return [@{@"builtInVideoDevices": @(c.builtIn), @"externalVideoDevices": @(c.external),
              @"otherBuiltInVideoDevices": @(c.otherBuiltIn), @"otherExternalVideoDevices": @(c.otherExternal),
              @"pianoFront": @((c.piano & 1) != 0), @"pianoRear": @((c.piano & 2) != 0)} mutableCopy];
}
#endif

typedef enum {
    CameraUnseen, CameraPinsOnly, CameraReadError, CameraExternalOnly, CameraBuiltIn, CameraPair, CameraPartial
} DiagCameraEvidence;

// The board survey and AVFoundation discovery are independent. Neither reads a frame.
static inline DiagCameraEvidence diagCamera(unsigned piano, bool builtIn, bool external, const char *survey, int64_t loads) {
    if (survey && strcmp(survey, "failed") == 0) return CameraReadError;
    if (piano) return piano == 3 ? CameraPair : CameraPartial;
    if (builtIn) return CameraBuiltIn;
    if (external) return CameraExternalOnly;
    if (survey && strcmp(survey, "complete") == 0 && loads > 0) return CameraPinsOnly;
    return CameraUnseen;
}

typedef enum {
    TorchUnknown, TorchNoResult, TorchReadOnly, TorchReady, TorchFault
} DiagTorchEvidence;

// Registration can precede the observer. Even a level 2 driver can refuse control.
static inline DiagTorchEvidence diagTorch(int64_t level, const char *survey, const char *state) {
    if (level != 1 && level != 2) return TorchUnknown;
    if (!survey || !*survey) return TorchNoResult;
    if (level == 1) return TorchReadOnly;
    if (strstr(survey, "not writable") || strstr(survey, "no flash") ||
        (state && (strstr(state, "unavailable") || strstr(state, "unconfirmed")))) return TorchFault;
    if (!state || !*state || strncmp(survey, "4ch rev ", 8)) return TorchNoResult;
    const char *end = strrchr(survey, ';');
    if (!end || strcmp(end, "; writable")) return TorchNoResult;
    // Sm8750Torch::summary and FlashHw::decodeFaults for channels 0 and 1.
    const char *status = strstr(survey, "; status ");
    unsigned a, b, c;
    if (!status || sscanf(status, "; status %2x %2x %2x", &a, &b, &c) != 3) return TorchNoResult;
    if ((a & 0x0f) || (b & 0x7f) || (c & 0x05)) return TorchFault;
    if (!strcmp(state, "off") || !strcmp(state, "off (the flash pulse completed)") ||
        !strcmp(state, "off (asked)") || !strcmp(state, "off (the time limit)") ||
        !strcmp(state, "off (system sleep)")) return TorchReady;
    unsigned ma;
    int consumed = 0;
    if ((sscanf(state, "on %3u mA (%n", &ma, &consumed) == 1 ||
         sscanf(state, "flash %3u mA (%n", &ma, &consumed) == 1) &&
        consumed && ma && strstr(state + consumed, "), off in ")) return TorchReady;
    return TorchFault;
}
