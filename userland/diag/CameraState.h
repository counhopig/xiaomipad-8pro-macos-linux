// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

typedef enum {
    CameraUnseen, CameraPinsOnly, CameraReadError, CameraExternalOnly, CameraBuiltIn
} DiagCameraEvidence;

// The board survey and AVFoundation discovery are independent. Neither reads a frame.
static inline DiagCameraEvidence diagCamera(bool builtIn, bool external, const char *survey, int64_t loads) {
    if (survey && strcmp(survey, "failed") == 0) return CameraReadError;
    if (builtIn) return CameraBuiltIn;
    if (external) return CameraExternalOnly;
    if (survey && strcmp(survey, "complete") == 0 && loads > 0) return CameraPinsOnly;
    return CameraUnseen;
}

typedef enum {
    TorchUnknown, TorchNoResult, TorchReadOnly, TorchStateOnly
} DiagTorchEvidence;

// Registration can precede the observer. Even a level 2 driver can refuse control.
static inline DiagTorchEvidence diagTorch(int64_t level, bool haveSurvey, bool haveState) {
    if (level == 1) return haveSurvey ? TorchReadOnly : TorchNoResult;
    if (level == 2) return haveSurvey && haveState ? TorchStateOnly : TorchNoResult;
    return TorchUnknown;
}
