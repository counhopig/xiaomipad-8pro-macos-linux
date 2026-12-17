// SPDX-License-Identifier: BSD-2-Clause-Patent
// The piano KC links this observer in place of the SmartSens capture service.
#include <IOKit/IOService.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IODeviceMemory.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSDictionary.h>
#include <pexpert/pexpert.h>
#include <LogLine.h>
#include "Sm8750CameraSurvey.h"

using namespace pianocamera;

namespace {
constexpr char kPrefix[] = "Sm8750Camera: ";
static_assert(kPinCount == 10, "piano survey needs both resets and both AVDD enables");

uint32_t loadWord(void *ctx, uint64_t pa)
{
  auto &failures = *static_cast<unsigned *>(ctx);
  IODeviceMemory *memory = IODeviceMemory::withRange(pa, sizeof(uint32_t));
  IOMemoryMap *mapping = memory ? memory->map(kIOMapAnywhere | kIOMapInhibitCache | kIOMapReadOnly) : nullptr;
  if (memory) memory->release();
  const uintptr_t va = mapping ? mapping->getVirtualAddress() : 0;
  uint32_t value = 0;
  if (va) value = *reinterpret_cast<volatile const uint32_t *>(va);
  else ++failures;
  if (mapping) mapping->release();
  return value;
}
}  // namespace

class Sm8750Camera : public IOService {
  OSDeclareDefaultStructors(Sm8750Camera)
 public:
  IOService *probe(IOService *provider, SInt32 *score) override;
  bool start(IOService *provider) override;
};

OSDefineMetaClassAndStructors(Sm8750Camera, IOService)

IOService *Sm8750Camera::probe(IOService *provider, SInt32 *score)
{
  if (!OSDynamicCast(IOPlatformExpertDevice, provider) || !sm8750camera::pianoSurveyEnabled(PE_boot_args())) return nullptr;
  return IOService::probe(provider, score);
}

bool Sm8750Camera::start(IOService *provider)
{
  if (!IOService::start(provider)) return false;
  unsigned failures = 0;
  Survey s;
  sm8750camera::pianoSurvey({&failures, loadWord}, s);
  if (!failures) {
    const auto &g = s.gcc;
    erhai_log::logf(kPrefix, "GCC AHB=%#x XO=%#x MCLK_AHB=%#x HF=%#x SF=%#x QMIP=%#x/%#x/%#x",
                    g.cameraAhb, g.cameraXo, g.mclkAhb, g.hfAxi, g.sfAxi, g.qmip[0], g.qmip[1], g.qmip[2]);
    erhai_log::logf(kPrefix, "GCC QUP2 vote=%#x branches=%#x/%#x/%#x/%#x/%#x SE1 cmd=%#x cfg=%#x",
                    g.qupVote, g.qup[0], g.qup[1], g.qup[2], g.qup[3], g.qup[4], g.s1RcgCmd, g.s1RcgCfg);
    for (unsigned i = 0; i < kPinCount; ++i) {
      erhai_log::logf(kPrefix, "%s GPIO%u cfg=%#x io=%#x", kPins[i].name, kPins[i].gpio, s.pins[i].cfg, s.pins[i].io);
    }
    OSDictionary *outputs = OSDictionary::withCapacity(4);
    if (outputs) {
      const bool complete = sm8750camera::controlOutputs(s, failures, [&](const Pin &pin, bool high) {
        if (high) erhai_log::logf(kPrefix, "%s GPIO%u configured for high output", pin.name, pin.gpio);
        return outputs->setObject(pin.name, high ? kOSBooleanTrue : kOSBooleanFalse);
      });
      if (complete) setProperty("GpioOutputHigh", outputs);
      outputs->release();
    }
  }
  const char *result = failures ? "failed" : "complete";
  erhai_log::logf(kPrefix, "survey %s: %u loads, %u mapping failures, no sensor access", result, s.loads - failures, failures);
  setProperty("sm8750-camera-survey", result);
  setProperty("sm8750-camera-loads", s.loads - failures, 32);
  registerService();
  return true;
}
