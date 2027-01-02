// SPDX-License-Identifier: BSD-2-Clause-Patent
// Origin: mccding/Snapdragon8Elite-Hackintosh PR 18 @ e28f14af (see NOTICE)
#ifndef PIANO_FP_CLIENT_H
#define PIANO_FP_CLIENT_H
#include <IOKit/IOKitLib.h>
#include "piano_gfpia.h"

typedef struct { io_connect_t connection; } PianoFpClient;

kern_return_t piano_fp_open(PianoFpClient *);
void piano_fp_close(PianoFpClient *);
void piano_fp_wipe_bio_request(PianoFpBioRequest *);
// Consumes and wipes the request even on transport failure.
kern_return_t piano_fp_arm_bio_unlock(PianoFpClient *, PianoFpBioRequest *);
GfTransport piano_fp_transport(PianoFpClient *);
#endif
