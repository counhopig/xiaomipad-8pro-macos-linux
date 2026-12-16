#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Generate the audio drivers' shared board description."""
from pathlib import Path
import sys
import tomllib

board = tomllib.loads(Path(sys.argv[1]).read_text())
lines = ['// SPDX-License-Identifier: BSD-2-Clause-Patent', '#pragma once']
for key, value in board['adsp'].items():
    lines.append(f'#define ERHAI_ADSP_{key.upper()} {value:#x}ULL')
audio = board['audio']
capture = audio.get('capture', {})
amp_backend = audio.get('amp_backend')
if not amp_backend:
    amp_backend = 'fs19xx' if (audio['tdm_slots'] == 4 and len(audio['i2c_pins']) == 1) else 'aw88261'
capture_backend = capture.get('backend')
if not capture_backend:
    capture_backend = 'va_dmic' if amp_backend == 'fs19xx' else 'wcd9390'
is_fs19xx = amp_backend == 'fs19xx'
is_va_dmic = capture_backend == 'va_dmic'

for key in ('tlmm', 'smmu', 'smmu_size', 'tdm_slots', 'sample_rate', 'slot_width'):
    lines.append(f'#define ERHAI_AUDIO_{key.upper()} {audio[key]:#x}U')
lines.append(f'#define ERHAI_AUDIO_BACKEND_FS19XX {1 if is_fs19xx else 0}U')
lines.append(f'#define ERHAI_AUDIO_CAPTURE_VA_DMIC {1 if is_va_dmic else 0}U')
lines.append(f'#define ERHAI_AUDIO_TDM_SYNC_MODE {audio.get("tdm_sync_mode", 1 if is_fs19xx else 0):#x}U')
lines.append(f'#define ERHAI_AUDIO_TDM_DATA_DELAY {audio.get("tdm_data_delay", 1 if is_fs19xx else 0):#x}U')
lines.append(f'#define ERHAI_AUDIO_TDM_EXTRA_CFG {0 if is_fs19xx else 1}U')
use_speaker_mix = 0 if (is_fs19xx or not audio.get('speaker_mix')) else 1
lines.append(f'#define ERHAI_AUDIO_USE_SPEAKER_MIX {use_speaker_mix}U')
lines.append(f'#define ERHAI_AUDIO_MIC_LPAIF {capture.get("lpaif", 3 if is_va_dmic else 1):#x}U')
lines.append(f'#define ERHAI_AUDIO_MIC_CODEC_DMA {capture.get("codec_dma", 1 if is_va_dmic else 4):#x}U')
lines.append(f'#define ERHAI_AUDIO_MIC_NEED_RX_MCLK {0 if is_va_dmic else 1}U')
lines.append(f'#define ERHAI_AUDIO_VA_MACRO {capture.get("va_macro", 0x07660000):#x}ULL')
lines.append(f'#define ERHAI_AUDIO_LPI_TLMM {capture.get("lpi", 0x07760000):#x}ULL')
lines.append(f'#define ERHAI_AUDIO_MIC_ROUTE {int(capture.get("mic_route", 0))}')
lines.append(f'#define ERHAI_AUDIO_VA_GAIN {int(capture.get("va_gain", 124))}U')

def array(key, values):
    lines.append(f'static const unsigned {key}[] = {{' + ', '.join(hex(v) for v in values) + '};')
array('erhai_speaker_mix', audio['speaker_mix'] if audio.get('speaker_mix') else [0])
array('erhai_tdm_pins', audio['tdm_pins'])
array('erhai_i2c_pins', [p for pair in audio['i2c_pins'] for p in pair])
array('erhai_amp_channels', [n for group in audio['amp_channels'] for n in group])
if is_fs19xx:
    # TDM slot order (TL, TR, BL, BR): reset GPIOs 129, 108, 128, 107; addresses 0x35, 0x37, 0x34, 0x36.
    array('erhai_amp_reset_gpios', audio.get('reset_gpios', [129, 108, 128, 107]))
    if 'amp_addresses' in audio:
        amp_addrs = audio['amp_addresses']
    else:
        slots = [n for group in audio['amp_channels'] for n in group]
        amp_addrs = [0x34 + slots.index(s) for s in range(len(slots))]
    array('erhai_amp_addresses', amp_addrs)
streams = []
for sid, mask in audio['pcm_stream_groups']:
    subset = mask
    while True:
        streams.append(sid | subset)
        if subset == 0:
            break
        subset = (subset - 1) & mask
array('erhai_audio_sids', sorted(set(streams)))
Path(sys.argv[2]).write_text('\n'.join(lines)+'\n')
