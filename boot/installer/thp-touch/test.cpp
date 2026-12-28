// SPDX-License-Identifier: Apache-2.0
#define HOST_TEST
#include "touch.cpp"
#include <cassert>
#include <sstream>

int main() {
    std::ostringstream text;
    text << "26 10 10 2";
    for (int count : {40, 60}) for (int i = 0; i < count; ++i) text << ' ' << i * 50;
    std::istringstream input(text.str());
    auto c = calibration(input, 26);
    for (auto s : {text.str(), text.str() + " 9", std::string("4 5")}) {
        std::istringstream bad(s);
        try { calibration(bad, s == text.str() ? 4 : 26); assert(false); }
        catch (const std::exception &) {}
    }
    Pointer pointer;
    Slot finger{0, 13, {}};
    auto one = std::span(&finger, 1);
    auto e = pointer.report(one);
    assert(e.size() == 6 && e[0].code == BTN_TOUCH && e[0].value == 1);
    assert(e[2].value == 13 && e[3].value == 0 && e[4].value == 2135 && e[5].type == EV_SYN);
    finger.contact.x = 31999; finger.contact.y = 21359;
    e = pointer.report(one);
    assert(e.size() == 5 && e[2].value == 3199 && e[3].value == 0);
    Slot two[] = {finger, finger};
    assert(pointer.report(two)[2].value == -1 && pointer.report(one).empty());
    assert(pointer.report({}).empty());
    assert(pointer.report(one)[0].value == 1);
    ++finger.tracking_id;
    assert(pointer.report(one)[0].value == 0);
    StreamReader reader;
    std::array<uint8_t, 32> invalid{};
    try {
        reader.feed(invalid, [](const auto &) { assert(false); });
        assert(false);
    } catch (const std::runtime_error &) {}
    LivePipeline pipeline(c, [](auto) { assert(false); });
    pipeline.feed({1, 1, 0, 1, 0, invalid}, 2);
    pipeline.feed({3, 3, 0, 1, 0, invalid}, LivePipeline::kStallNs + 4);
    assert(pipeline.stats.invalid == 1 && pipeline.stats.discontinuities == 1 && pipeline.stats.stale == 1);
}
