#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Generate the immutable panel description, HiDPI render limits and SMMU window size."""
import json
from pathlib import Path
import sys
import tomllib


# VESA DSC 1.1 pre-SCR recommended RC parameters for 10 bpc, 8 bpp (NT36532 / piano).
_DSC11_10BPC_8BPP_BUF_THRESH = (
    896, 1792, 2688, 3584, 4480, 5376, 6272, 6720, 7168, 7616, 7744, 7872, 8000, 8064,
)
_DSC11_10BPC_8BPP_MIN_QP = (0, 4, 5, 5, 7, 7, 7, 7, 7, 7, 9, 9, 9, 11, 17)
_DSC11_10BPC_8BPP_MAX_QP = (8, 8, 9, 10, 11, 11, 11, 12, 13, 14, 15, 16, 17, 17, 19)
_DSC11_10BPC_8BPP_BPG_OFF = (2, 0, 0, -2, -4, -6, -8, -8, -8, -10, -10, -12, -12, -12, -12)

def _div_round_up(a, b):
    return (a + b - 1) // b


def _pack_dsc_pps(pw, ph, dsc):
    """Pack a 128-byte VESA DSC PPS per Table 4.1 / Annex A for panels that require MIPI DSI PPS (0x0A)."""
    major, minor = int(dsc['version'][0]), int(dsc['version'][1])
    bpc = int(dsc['bpc'])
    bpp = int(dsc['bpp'])
    bpp16 = bpp * 16
    sw, sh = int(dsc['slice'][0]), int(dsc['slice'][1])
    block_pred = 1 if dsc['block_prediction'] else 0
    line_buf_depth = int(dsc.get('line_buf_depth', bpc + 1))
    rc_model_size = int(dsc.get('rc_model_size', 8192))
    mux_word_size = int(dsc.get('mux_word_size', 48))
    initial_xmit_delay = int(dsc.get('initial_xmit_delay', 512))
    initial_offset = int(dsc.get('initial_offset', 6144))
    first_line_bpg_offset = int(dsc.get('first_line_bpg_offset', 13 if (major == 1 and minor == 1 and bpc == 10) else 12))
    flatness_min_qp = int(dsc.get('flatness_min_qp', 7 if bpc == 10 else 3))
    flatness_max_qp = int(dsc.get('flatness_max_qp', 16 if bpc == 10 else 12))
    rc_quant_incr0 = int(dsc.get('rc_quant_incr_limit0', 15 if bpc == 10 else 11))
    rc_quant_incr1 = int(dsc.get('rc_quant_incr_limit1', 15 if bpc == 10 else 11))
    rc_edge_factor = int(dsc.get('rc_edge_factor', 6))
    rc_tgt_low = int(dsc.get('rc_tgt_offset_low', 3))
    rc_tgt_high = int(dsc.get('rc_tgt_offset_high', 3))
    buf_thresh = list(dsc.get('buf_thresh', _DSC11_10BPC_8BPP_BUF_THRESH))
    min_qp = list(dsc.get('range_min_qp', _DSC11_10BPC_8BPP_MIN_QP))
    max_qp = list(dsc.get('range_max_qp', _DSC11_10BPC_8BPP_MAX_QP))
    if 'range0_max_qp' in dsc:
        max_qp[0] = int(dsc['range0_max_qp'])
    bpg_off = list(dsc.get('range_bpg_offset', _DSC11_10BPC_8BPP_BPG_OFF))

    chunk_size = _div_round_up(sw * bpp16, 8 * 16)
    groups_per_line = _div_round_up(sw, 3)
    extra = 3 * (mux_word_size + (4 * bpc + 4) - 2)
    slice_bits = 8 * chunk_size * sh
    while extra > 0 and (slice_bits - extra) % mux_word_size:
        extra -= 1
    initial_scale = (8 * rc_model_size) // (rc_model_size - initial_offset)
    if groups_per_line < initial_scale - 8:
        initial_scale = groups_per_line + 8
    scale_dec = groups_per_line // (initial_scale - 8) if initial_scale > 8 else 4095
    final_offset = rc_model_size - (initial_xmit_delay * bpp16 + 8) // 16 + extra
    nfl_bpg = ((first_line_bpg_offset << 11) + (sh - 1) - 1) // (sh - 1)
    groups_total = groups_per_line * sh
    slice_bpg = (((rc_model_size - initial_offset + extra) << 11) + groups_total - 1) // groups_total
    final_scale = (rc_model_size * 8) // (rc_model_size - final_offset)
    scale_inc = (final_offset << 11) // ((nfl_bpg + slice_bpg) * (final_scale - 9)) if final_scale > 9 else 0
    rbs_min = rc_model_size - initial_offset + _div_round_up(initial_xmit_delay * bpp16, 16) + groups_per_line * first_line_bpg_offset
    hrd_delay = _div_round_up(rbs_min * 16, bpp16)
    initial_dec_delay = hrd_delay - initial_xmit_delay

    b = [0] * 128
    b[0] = (major << 4) | minor
    b[3] = (bpc << 4) | line_buf_depth
    b[4] = ((bpp16 >> 8) & 0x3) | (1 << 4) | (block_pred << 5)
    b[5] = bpp16 & 0xff
    b[6], b[7] = (ph >> 8) & 0xff, ph & 0xff
    b[8], b[9] = (pw >> 8) & 0xff, pw & 0xff
    b[10], b[11] = (sh >> 8) & 0xff, sh & 0xff
    b[12], b[13] = (sw >> 8) & 0xff, sw & 0xff
    b[14], b[15] = (chunk_size >> 8) & 0xff, chunk_size & 0xff
    b[16], b[17] = (initial_xmit_delay >> 8) & 0x3, initial_xmit_delay & 0xff
    b[18], b[19] = (initial_dec_delay >> 8) & 0xff, initial_dec_delay & 0xff
    b[21] = initial_scale & 0xff
    b[22], b[23] = (scale_inc >> 8) & 0xff, scale_inc & 0xff
    b[24], b[25] = (scale_dec >> 8) & 0xf, scale_dec & 0xff
    b[27] = first_line_bpg_offset & 0xff
    b[28], b[29] = (nfl_bpg >> 8) & 0xff, nfl_bpg & 0xff
    b[30], b[31] = (slice_bpg >> 8) & 0xff, slice_bpg & 0xff
    b[32], b[33] = (initial_offset >> 8) & 0xff, initial_offset & 0xff
    b[34], b[35] = (final_offset >> 8) & 0xff, final_offset & 0xff
    b[36], b[37] = flatness_min_qp & 0xff, flatness_max_qp & 0xff
    b[38], b[39] = (rc_model_size >> 8) & 0xff, rc_model_size & 0xff
    b[40] = rc_edge_factor & 0xff
    b[41], b[42] = rc_quant_incr0 & 0xff, rc_quant_incr1 & 0xff
    b[43] = (rc_tgt_high << 4) | rc_tgt_low
    for i, t in enumerate(buf_thresh):
        b[44 + i] = (int(t) >> 6) & 0xff
    for i in range(15):
        v = ((int(min_qp[i]) & 0x1f) << 11) | ((int(max_qp[i]) & 0x1f) << 6) | (int(bpg_off[i]) & 0x3f)
        b[58 + 2 * i] = (v >> 8) & 0xff
        b[59 + 2 * i] = v & 0xff
    return b


def _pnp_id(code):
    if len(code) != 3 or not all('A' <= c <= 'Z' for c in code):
        raise ValueError(f'Invalid 3-letter PNP manufacturer ID: {code!r}')
    return ((ord(code[0]) - 64) << 10) | ((ord(code[1]) - 64) << 5) | (ord(code[2]) - 64)


def _strip_rate_regs(cmds):
    """Strip trailing 0xb2/0xb3 rate commands when DpuCold emits them dynamically for the live mode."""
    out = [list(c) for c in cmds]
    while out and len(out[-1]) == 2 and out[-1][0] in (0xb2, 0xb3):
        out.pop()
    return out


def _format_cmd_array(name, cmds):
    lines = [
        f'constexpr unsigned {name}Count = {len(cmds)};',
        f'constexpr uint8_t {name}[] = {{',
        *('  ' + ', '.join(f'{b:#04x}' for b in [len(c), *c]) + ',' for c in cmds),
        '};',
    ]
    return lines


def generate(board):
    cfg = tomllib.loads(board.read_text())
    display = cfg['display']
    panel = display['panel']
    dsc = panel['dsc']
    power = panel['power']
    hidpi = display['hidpi']
    gop = tomllib.loads(board.with_name('gop.toml').read_text())['arm-io']['gop-display']
    geometry = gop['u32']
    memory = gop['u64']

    pw, ph = panel['active']
    backing = []
    for pct in hidpi['scales_percent']:
        lw = (pw * 100 + pct // 2) // pct
        lh = (ph * 100 + pct // 2) // pct
        backing.append((2 * lw, 2 * lh))
    max_render_w = (max(w for w, _ in backing) + 127) & ~127
    max_render_h = (max(h for _, h in backing) + 127) & ~127

    # Four trailing guard pages plus one page of base-offset slack, rounded to a power-of-two >= 32 MiB.
    needed_bytes = max_render_w * max_render_h * 4 + 5 * 4096
    slot_bytes = 32 << 20
    while slot_bytes < needed_bytes:
        slot_bytes <<= 1

    product_id = int(hidpi['product_id'])
    builtin_ascii = ('A' + str(product_id)).encode('ascii')
    if len(builtin_ascii) > 8:
        raise ValueError(f'Built-in ProductID {builtin_ascii!r} exceeds 64 bits')
    builtin_product_id = int.from_bytes(builtin_ascii, 'little')

    edid = display['edid']
    mfg_id = edid['manufacturer_id']
    legacy_mfg_id = int(edid.get('legacy_manufacturer_id', _pnp_id(mfg_id)))
    product_name = edid.get('product_name', cfg['adt']['product']['string']['product-name'])

    # panel-novatek-nt36532.c: piano_reset and the ID low/high entries for CSOT and BOE.
    id_gpio = int(power['id_gpio'])
    reset_ms = power['reset_ms']
    reset_levels = power['reset_levels']
    if len(reset_ms) != 4 or len(reset_levels) != len(reset_ms):
        raise ValueError('NT36532 requires four reset levels and four delays')
    variants = panel['variants']
    if len(variants) != 2:
        raise ValueError('NT36532 requires both CSOT and BOE configurations')
    send_pps = dsc['send_pps']
    pps_bytes = _pack_dsc_pps(pw, ph, dsc) if send_pps else [0] * 128
    boot_mode_index = [mode['hz'] for mode in panel['modes']].index(panel['boot_hz'])

    external = display.get('external')
    if external is not None and external['mixers'] != [4, 5]:
        raise ValueError('piano reserves LM0..3 for the panel and LM4..5 for DisplayPort')
    lines = ['// SPDX-License-Identifier: BSD-2-Clause-Patent', '#pragma once',
             '#include <stdint.h>', f'#define PIANO_DPU_PANEL_NAME {json.dumps(panel["model"])}',
             f'#define SM8750_DPU_EXTERNAL {int(external is not None)}',
             'namespace sm8750dpu {',
             'constexpr unsigned kPanelLinks = 2;',
             'constexpr bool kExternal = SM8750_DPU_EXTERNAL;',
             f'constexpr unsigned kExternalMixer = {external["mixers"][0] if external else 0};']
    for name, field in [('kPanelWidth', 'width'), ('kPanelHeight', 'height'), ('kSplashStride', 'stride')]:
        lines.append(f'constexpr uint32_t {name} = {geometry["framebuffer-" + field]};')
    for name, field in [('kSplash', 'base'), ('kSplashBytes', 'size')]:
        lines.append(f'constexpr uint64_t {name} = {memory["framebuffer-" + field]:#x}ULL;')
    lines += [
        f'constexpr uint32_t kRenderMaxWidth = {max_render_w}u;',
        f'constexpr uint32_t kRenderMaxHeight = {max_render_h}u;',
        f'constexpr uint32_t kSmmuSlotBytes = {slot_bytes:#x}u;',
        f'constexpr uint32_t kProductId = {product_id:#x}u;',
        f'constexpr uint64_t kBuiltinProductId = {builtin_product_id:#x}ULL;',
        f'constexpr char kManufacturerId[] = {json.dumps(mfg_id)};',
        f'constexpr uint32_t kLegacyManufacturerId = {legacy_mfg_id:#x}u;',
        f'constexpr char kProductName[] = {json.dumps(product_name)};',
        f'constexpr unsigned kBootModeIndex = {boot_mode_index}u;',
        f'constexpr uint32_t kDscMinor = {dsc["version"][1]}u;',
        f'constexpr uint32_t kDscBpc = {dsc["bpc"]}u;',
        f'constexpr uint32_t kDscBpp = {dsc["bpp"]}u;',
        f'constexpr uint32_t kSliceWidth = {dsc["slice"][0]}u;',
        f'constexpr uint32_t kSliceHeight = {dsc["slice"][1]}u;',
        f'constexpr uint32_t kSlicesPerLink = {dsc["slices_per_link"]}u;',
        f'constexpr bool kDscBlockPrediction = {"true" if dsc["block_prediction"] else "false"};',
        f'constexpr bool kPanelSendPps = {"true" if send_pps else "false"};',
        'constexpr uint8_t kPanelPps[128] = {',
        *('  ' + ', '.join(f'{b:#04x}' for b in pps_bytes[i:i + 16]) + ',' for i in range(0, 128, 16)),
        '};',
        f'constexpr char kPanelVddio[] = {json.dumps(power["vddio"])};',
        f'constexpr unsigned kPanelVspGpio = {power["vsp_gpio"]}, kPanelVsnGpio = {power["vsn_gpio"]}, '
        f'kPanelResetGpio = {power["reset_gpio"]};',
        f'constexpr unsigned kPanelIdGpio = {id_gpio:#x}u;',
        'constexpr bool kPanelHasIdGpio = kPanelIdGpio != 0xffffffffu;',
        'constexpr uint32_t kPanelOnMs[3] = {' + ', '.join(map(str, power['on_ms'])) + '};',
        'constexpr uint32_t kPanelResetMs[3] = {' + ', '.join(map(str, reset_ms[:3])) + '};',
        f'constexpr unsigned kPanelResetSteps = {len(reset_ms)}u;',
        'constexpr bool kPanelResetLevel[] = {' + ', '.join('true' if lvl else 'false' for lvl in reset_levels) + '};',
        'constexpr uint32_t kPanelResetDelayMs[] = {' + ', '.join(map(str, reset_ms)) + '};',
        'constexpr uint32_t kPanelOffMs[3] = {' + ', '.join(map(str, power['off_ms'])) + '};',
        *(f'constexpr uint32_t {name} = {power[key]}u;' for name, key in (
            ('kPanelSleepOutMs', 'sleep_out_ms'), ('kPanelDisplayOnMs', 'display_on_ms'),
            ('kPanelDisplayOffMs', 'display_off_ms'), ('kPanelSleepInMs', 'sleep_in_ms'))),
        '// The on-commands: each a length byte, then the DCS command and its parameters.',
    ]
    for idx, variant in enumerate(variants):
        name = 'kPanelOn' if idx == 0 else f'kPanelOnVariant{idx}'
        lines += _format_cmd_array(name, _strip_rate_regs(variant['on_commands']))
    lines += [
        'struct PanelVariant { const char *name; const uint8_t *on; unsigned onCount; bool rateB2First; };',
        f'constexpr unsigned kPanelVariantCount = {len(variants)}u;',
        'constexpr PanelVariant kPanelVariants[] = {',
    ]
    for idx, v in enumerate(variants):
        arr = 'kPanelOn' if idx == 0 else f'kPanelOnVariant{idx}'
        b2_first = 'true' if v['rate_b2_first'] else 'false'
        lines.append(f'  {{{json.dumps(v["name"])}, {arr}, {arr}Count, {b2_first}}},')
    lines += [
        '};',
        'struct Mode { unsigned hz, hfp, hsync, hbp, vfp, vsync, vbp; uint8_t b2 = 0, b3 = 0; bool hasRateRegs = false; };',
        'constexpr Mode kModes[] = {',
    ]
    for mode in panel['modes']:
        hfp, hsync, hbp = mode['horizontal_per_link']
        hz = int(mode['hz'])
        b2, b3 = int(mode['b2']), int(mode['b3'])
        row = (hz, 2 * hfp, 2 * hsync, 2 * hbp, *mode['vertical'])
        lines.append('  {' + ', '.join(map(str, row)) + f', {b2:#04x}, {b3:#04x}, true}},')
    return '\n'.join([*lines, '};', '} // namespace sm8750dpu', ''])


if __name__ == '__main__':
    Path(sys.argv[2]).write_text(generate(Path(sys.argv[1])))
