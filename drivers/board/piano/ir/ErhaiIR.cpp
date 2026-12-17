// SPDX-License-Identifier: GPL-2.0-or-later
// Boot observation of the SPI15 IR pins and shared GCC state. No transmitter.
#include <IOKit/IOService.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IODeviceMemory.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <pexpert/pexpert.h>
#include "upstream/PianoIR/IrBus.h"

namespace {
using namespace pianoir;

// PE_parse_boot_argn can treat a bare name as true. Require one literal opt-in.
bool enabled(const char *args)
{
    constexpr char key[] = "piano-ir";
    constexpr size_t n = sizeof key - 1;
    bool seen = false;
    while (args && *args) {
        while (*args == ' ' || *args == '\t') ++args;
        const char *begin = args;
        while (*args && *args != ' ' && *args != '\t') ++args;
        const size_t len = args - begin;
        if (len < n || __builtin_memcmp(begin, key, n) || (len > n && begin[n] != '=')) continue;
        if (seen || len != n + 2 || begin[n + 1] != '1') return false;
        seen = true;
    }
    return seen;
}

bool readWord(uint64_t pa, uint32_t &out)
{
    IODeviceMemory *memory = IODeviceMemory::withRange(pa, sizeof out);
    if (!memory) return false;
    IOMemoryMap *map = memory->map(kIOMapAnywhere | kIOMapInhibitCache | kIOMapReadOnly);
    memory->release();
    if (!map) return false;
    const uintptr_t va = map->getVirtualAddress();
    if (va) out = *reinterpret_cast<volatile const uint32_t *>(va);
    map->release();
    return va != 0;
}

bool number(OSDictionary *d, const char *key, uint32_t value)
{
    OSNumber *n = OSNumber::withNumber(value, 32);
    if (!n) return false;
    const bool ok = d->setObject(key, n);
    n->release();
    return ok;
}

bool collect(OSDictionary *d)
{
    constexpr const char *ctlKey[] = {"Gpio28Ctl", "Gpio29Ctl", "Gpio30Ctl", "Gpio31Ctl"};
    constexpr const char *ioKey[] = {"Gpio28Io", "Gpio29Io", "Gpio30Io", "Gpio31Io"};
    for (unsigned i = 0; i < kPins; ++i) {
        const uint64_t base = kTlmm + kGpio[i] * kTlmmStride;
        uint32_t ctl, io;
        if (!readWord(base + kCtl, ctl) || !readWord(base + kIo, io) ||
            !number(d, ctlKey[i], ctl) || !number(d, ioKey[i], io)) return false;
        if (i == kMosi && !number(d, "MosiGpioOutputLow", mosiDark(ctl, io))) return false;
    }
    uint32_t raw;
    if (!readWord(kGcc + kGccVote, raw) || !number(d, "Wrap2Vote", raw)) return false;
    // Only the AHB branches define HWCG at bit 1. Preserve raw CBCRs.
    constexpr const char *cbcr[] = {"MAhbCBCR", "SAhbCBCR", "CoreCBCR", "Core2xCBCR", "S7CBCR"};
    for (unsigned i = 0; i < sizeof kBranches / sizeof kBranches[0]; ++i)
        if (!readWord(kGcc + kBranches[i].cbcr, raw) || !number(d, cbcr[i], raw)) return false;

    // Under DFS this describes performance level zero, regardless of the active level.
    bool ok = true;
    const IrClock s7 = irClock([&](uint32_t offset) {
        uint32_t word = 0;
        if (ok) ok = readWord(kGcc + offset, word);
        return word;
    });
    return ok && number(d, "S7Cmd", s7.cmd) && number(d, "S7Dfs", s7.dfs) &&
           number(d, "S7ClkSel0Cfg", s7.cfg) && number(d, "S7ClkSel0M", s7.m) &&
           number(d, "S7ClkSel0N", s7.n) && number(d, "S7ClkSel0Hz", s7.sourceHz);
}
} // namespace

class ErhaiIR : public IOService {
    OSDeclareDefaultStructors(ErhaiIR)
public:
    IOService *probe(IOService *provider, SInt32 *score) override {
        if (!OSDynamicCast(IOPlatformExpertDevice, provider) || !enabled(PE_boot_args())) return nullptr;
        return IOService::probe(provider, score);
    }

    bool start(IOService *provider) override {
        if (!IOService::start(provider)) return false;
        OSDictionary *d = OSDictionary::withCapacity(21);
        if (!d) return false;
        const bool ok = collect(d) && setProperty("BootIRSurvey", d);
        d->release();
        if (ok) registerService();
        return ok;
    }
};
OSDefineMetaClassAndStructors(ErhaiIR, IOService)
