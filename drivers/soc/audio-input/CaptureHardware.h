// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
namespace piano {
// Called once from pianocapture::initialize() before HardwareJobs or disconnect() can run.
bool captureHardwareInit();
// Called by the audio worker after the capture plan has obtained its PRM clocks.
// owner is the PianoAudio IOService used for hardware status properties.
int captureHardwareOn(void *owner);
int captureHardwareOff(void *owner);
// Cancel and wait for any deferred capture-hardware callback without touching clocks or MMIO.
void captureHardwareCancel();
}
