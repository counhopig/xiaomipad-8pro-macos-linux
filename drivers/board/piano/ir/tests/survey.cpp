// SPDX-License-Identifier: GPL-2.0-or-later
#include "../ErhaiIR.cpp"
#include <set>

static IOPlatformExpertDevice provider;

static void attempt(bool expect, bool canStart = true, bool canPublish = true)
{
    ErhaiIR service;
    service.canStart = canStart;
    service.canPublish = canPublish;
    requests.clear();
    OSNumber::calls = 0;
    const auto saved = words;
    assert(service.probe(&provider, nullptr) == &service);
    assert(service.start(&provider) == expect);
    assert(service.registered == expect);
    assert(words == saved && !IODeviceMemory::live && !IOMemoryMap::live);
    assert(!OSDictionary::live && !OSNumber::live);
    const auto &out = service.snapshot;
    if (!expect) {
        assert(out.empty());
        if (!canStart) assert(requests.empty());
        return;
    }
    assert(requests.size() == 19 && out.size() == 21);
    assert(std::set<uint64_t>(requests.begin(), requests.end()).size() == 19);
    assert(out.at("Wrap2Vote") == 0x2000f && out.at("S7CBCR") == 0x80000002);
    assert(out.at("CoreCBCR") == 0x44 && out.at("Core2xCBCR") == 0x55);
    assert(out.at("MAhbCBCR") == 0x22 && out.at("SAhbCBCR") == 0x33);
    assert(out.at("S7Dfs") == words.at(0x11e8cc));
    assert(out.at("S7ClkSel0Hz") == (words.at(0x11e8cc) ? 300000000u : 19200000u));
    for (unsigned p = 28; p <= 31; ++p) {
        const std::string key = "Gpio" + std::to_string(p);
        assert(out.at(key + "Ctl") == words.at(0xf100000 + 4096 * p));
        assert(out.at(key + "Io") == words.at(0xf100004 + 4096 * p));
    }
    assert(out.at("MosiGpioOutputLow") ==
           (words.at(0xf11d000) == 0x200 && words.at(0xf11d004) == 0));
}

int main()
{
    ErhaiIR service;
    for (const char *s : {"", "piano-ir", "piano-ir=0", "piano-ir=2", "piano-ir=01", "piano-ir=-1",
                          "piano-ir-gpi=1", "xpiano-ir=1", "piano-ir=1x", "piano-ir=1 piano-ir",
                          "piano-ir=1\tpiano-ir=1", "piano-ir=0 piano-ir=1", "piano-ir=1 piano-ir=0"}) {
        arguments = s;
        assert(!service.probe(&provider, nullptr));
    }
    arguments = nullptr;
    assert(!service.probe(&provider, nullptr));
    arguments = "x=1\tpiano-ir=1  unrelated=0 ";
    IOService other;
    assert(!service.probe(&other, nullptr) && requests.empty());
    for (unsigned p = 28; p <= 31; ++p) {
        words[0xf100000 + 4096 * p] = p;
        words[0xf100004 + 4096 * p] = p + 4;
    }
    words[0xf11d000] = 0x200;
    words[0xf11d004] = 0;
    words[0x152010] = 0x2000f;
    words[0x123298] = 0x22;
    words[0x12329c] = 0x33;
    words[0x1232a0] = 0x44;
    words[0x1232b4] = 0x55;
    words[0x11e8a8] = 0x80000002;
    for (uint64_t pa : {0x11e8b8, 0x11e8cc, 0x11e8bc, 0x11e8c0, 0x11e8c4}) words[pa] = 0;
    attempt(true);
    attempt(false, false);
    attempt(false, true, false);
    for (auto fail : {&failMemory, &failMap, &failAddress}) {
        for (*fail = 1; *fail <= 19; ++*fail) attempt(false);
        *fail = 0;
    }
    OSDictionary::fail = true;
    attempt(false);
    OSDictionary::fail = false;
    for (auto fail : {&OSNumber::failAt, &OSDictionary::failInsert}) {
        for (*fail = 1; *fail <= 21; ++*fail) attempt(false);
        *fail = 0;
    }
    for (uint64_t pa : {0x11e8bc, 0x11e8c0, 0x11e8c4}) words.erase(pa);
    words[0x11e8cc] = 7;  // DFS on, active index 3. Report CLK_SEL 0 only.
    words[0x11e8d4] = 0x600;
    words[0x11e914] = 0;
    words[0x11e954] = 0;
    arguments = "piano-ir=1";
    attempt(true);
    for (unsigned io : {1, 2, 3}) { words[0xf11d004] = io; attempt(true); }
    words[0xf11d004] = 0;
    for (unsigned ctl : {0, 0x204, 0xa00}) { words[0xf11d000] = ctl; attempt(true); }
}
