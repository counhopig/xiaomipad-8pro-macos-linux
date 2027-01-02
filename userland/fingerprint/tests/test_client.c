// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "PianoFingerprintAbi.h"
#include <assert.h>
#include <stddef.h>
#include <stdio.h>

typedef int kern_return_t;
typedef struct { int connection; } PianoFpClient;
enum { KERN_SUCCESS, kIOReturnBadMessageID, Offline };
static unsigned calls;
static size_t returned;
static int status;
static kern_return_t IOConnectCallStructMethod(int connection, uint32_t selector,
        const void *in, size_t n, void *out, size_t *size) {
    assert(connection && !in && !n);
    ++calls;
    *size = returned;
    if (selector == PianoFpSendRequest && returned == 100)
        ((PianoFpSendResponse *)out)->bindingStatus = PianoFpBindingUnbound;
    return status;
}
#include "client.inc"

int main(void) {
    _Static_assert(PIANO_FP_ABI_VERSION == 2 && sizeof(PianoFpSendResponse) == 100 &&
                   offsetof(PianoFpSendResponse, bindingStatus) == 96, "ABI 2 wire sizes");
    PianoFpClient client = {1};
    PianoFpSendResponse out = {.commandStatus = 42};
    for (returned = 0; returned <= 101; ++returned) {
        out.bindingStatus = PianoFpBindingBound;
        int result = call(&client, PianoFpSendRequest, NULL, 0, &out, sizeof(out));
        assert(calls == returned + 1 && out.commandStatus == 42);
        if (returned == 96) assert(!result && out.bindingStatus == PianoFpBindingNone);
        else if (returned == 100) assert(!result && out.bindingStatus == PianoFpBindingUnbound);
        else assert(result == kIOReturnBadMessageID);
    }
    returned = 96;
    assert(!call(&client, PianoFpSendRequest, NULL, 0, &out, 96));
    assert(call(&client, PianoFpSendRequest, NULL, 0, &out, 99) == kIOReturnBadMessageID);
    assert(call(&client, PianoFpSendRequest + 1, NULL, 0, &out, sizeof(out)) == kIOReturnBadMessageID);
    status = Offline;
    assert(call(&client, PianoFpSendRequest, NULL, 0, &out, sizeof(out)) == Offline);
    puts("PASS ABI 2 legacy and extended replies, malformed lengths rejected, no replay");
}
