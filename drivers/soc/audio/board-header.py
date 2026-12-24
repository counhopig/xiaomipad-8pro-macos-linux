#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Generate the audio drivers' shared board description."""
from pathlib import Path
import sys
import tomllib

board = tomllib.loads(Path(sys.argv[1]).read_text())
lines = ['// SPDX-License-Identifier: BSD-2-Clause-Patent', '#pragma once']
for key, value in board['adsp'].items():
    lines.append(f'#define PIANO_ADSP_{key.upper()} {value:#x}ULL')
audio = board['audio']
capture = audio['capture']
if audio.get('amp_backend') != 'fs19xx' or capture.get('backend') != 'va_dmic':
    raise SystemExit('The Xiaomi Pad 8 Pro requires FS19xx amplifiers and VA DMIC capture')

for key in ('tlmm', 'smmu', 'smmu_size', 'tdm_slots', 'sample_rate', 'slot_width'):
    lines.append(f'#define PIANO_AUDIO_{key.upper()} {audio[key]:#x}U')
lines.append('#define PIANO_AUDIO_BACKEND_FS19XX 1U')
lines.append('#define PIANO_AUDIO_CAPTURE_VA_DMIC 1U')
lines.append(f'#define PIANO_AUDIO_TDM_SYNC_MODE {audio.get("tdm_sync_mode", 1):#x}U')
lines.append(f'#define PIANO_AUDIO_TDM_DATA_DELAY {audio.get("tdm_data_delay", 1):#x}U')
lines.append('#define PIANO_AUDIO_TDM_EXTRA_CFG 0U')
lines.append('#define PIANO_AUDIO_USE_SPEAKER_MIX 0U')
lines.append(f'#define PIANO_AUDIO_MIC_LPAIF {capture.get("lpaif", 3):#x}U')
lines.append(f'#define PIANO_AUDIO_MIC_CODEC_DMA {capture.get("codec_dma", 1):#x}U')
lines.append('#define PIANO_AUDIO_MIC_NEED_RX_MCLK 0U')
lines.append(f'#define PIANO_AUDIO_VA_MACRO {capture["va_macro"]:#x}ULL')
lines.append(f'#define PIANO_AUDIO_LPI_TLMM {capture["lpi"]:#x}ULL')
lines.append(f'#define PIANO_AUDIO_MIC_ROUTE {int(capture.get("mic_route", 0))}')
lines.append(f'#define PIANO_AUDIO_VA_GAIN {int(capture.get("va_gain", 124))}U')

def array(key, values):
    lines.append(f'static const unsigned {key}[] = {{' + ', '.join(hex(v) for v in values) + '};')
array('piano_speaker_mix', audio['speaker_mix'] if audio.get('speaker_mix') else [0])
array('piano_speaker_route', [v for row in audio['speaker_route'] for v in row])
array('piano_tdm_pins', audio['tdm_pins'])
array('piano_i2c_pins', [p for pair in audio['i2c_pins'] for p in pair])
array('piano_amp_channels', [n for group in audio['amp_channels'] for n in group])
array('piano_amp_reset_gpios', audio['reset_gpios'])
array('piano_amp_addresses', audio['amp_addresses'])
streams = []
for sid, mask in audio['pcm_stream_groups']:
    subset = mask
    while True:
        streams.append(sid | subset)
        if subset == 0:
            break
        subset = (subset - 1) & mask
array('piano_audio_sids', sorted(set(streams)))
Path(sys.argv[2]).write_text('\n'.join(lines)+'\n')
