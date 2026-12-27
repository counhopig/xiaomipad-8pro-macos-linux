// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once

namespace cover {

// Only the retained worker owns these resources. A missed IRQ or a storm
// disables waiting but does not undo Pin::open(), so inspect ownership here.
template <class Pin, class Service>
void releaseResources(Pin &data, Pin &status, Pin &hall, Service *&policy)
{
  if (policy) {
    auto *held = policy;
    policy = nullptr;
    held->release();
  }
  auto close = [](Pin &pin) {
    if (!pin.ok) return;
    // As in PianoTouch::releaseIrq, mask the GPIO before withdrawing it
    // from the summary handler, then make its table slot available again.
    pin.mask();
    __atomic_store_n(&pin.s->gpio1[pin.slot], 0u, __ATOMIC_RELEASE);
    __atomic_fetch_and(&pin.s->claimed, ~(1u << pin.slot), __ATOMIC_RELEASE);
    pin.ok = false;
  };
  // Both optional pins kick the data GPIO's wake slot.
  close(hall);
  close(status);
  close(data);
}

}  // namespace cover
