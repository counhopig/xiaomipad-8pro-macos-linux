# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Compile the recording path against a packet sink without requiring Metal or an Objective-C runtime."""
from pathlib import Path

metal = Path('userland/metal')
driver = metal / 'driver'


def section(file, start, stop):
    source = (driver / file).read_text()
    left = source.index(start)
    return source[left:source.index(stop, left)]


stubs, checks = Path(__file__).with_suffix('.cpp').read_text().split('// Driver definitions')
print(stubs)
print('namespace adreno {')
print(section('../backend/record.cc', 'void recycle(', 'void dispatch('))
print(section('../backend/record.cc', 'void writeTimestamp(', 'void waitForTimestamps('))
print('}')
print(section('Upkeep.mm', 'void Upkeep::release()', '    for (VkQueryPool'))
print('    finishRelease(); }')
print(section('Recording.h', 'struct Segment {', 'NSError *commandBufferError'))
print(section('metal4/CommandBuffer4.h', 'struct Recorded {', '    OpenPass head') + '};')
print(section('Recording.mm', 'Recording::Recording(', 'void Recording::step('))
print(section('Recording.mm', 'void Recording::waitForEvent(', 'void Recording::updateFence(').replace('[call copy]', 'call'))
print('void Recording::close()' + (driver / 'Recording.mm').read_text().split('void Recording::close()')[1].replace('@"', '"'))
print('void commit(Commit *commit, std::vector<std::unique_ptr<Recorded>> &all, AdrenoDevice *_device) {')
print(section('metal4/Queue4.mm', '    for (const auto &one : all) commit', '    [self submit:commit];'))
print('}')
print('void Commit::finish(NSError *error) {')
print(section('metal4/Queue4.mm', '    for (const auto &one : _recordings) error', '    dispatch_async(_feedbackQueue'))
print('    reported = {whole.start, whole.end}; }')
print('void explicitSample(Recording &r) {')
sample = section('metal4/CommandBuffer4.mm', '    adreno::writeTimestamp(', '\n}')
print(sample.replace('_recorded->recording->', 'r.').replace('[heap addressOf:index]', '80'))
print('}')
print(checks)
