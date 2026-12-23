# SPDX-License-Identifier: BSD-2-Clause-Patent
"""RAM UEFI trial-boot nonce, SDAM2 acknowledgement validation, and menu cleanup helpers."""
import base64
import binascii
import secrets

from transport import FASTBOOT_TIMEOUT

STAGE0_SDAM_BYTES = 8
STAGE0_SDAM_TRIAL_BYTES = 2
STAGE0_SDAM_TRIAL_ACK_FLAG = 0x80
STAGE0_SDAM_TRIAL_NONCE_MASK = 0x7F
# XNU 0056 timed reset. The first piano desktop trial cleared SDAM2 and reset at 180 s.
TRIAL_RESET_SECONDS = 180
TRIAL_BOOT_ARGS = f'piano-reset-after={TRIAL_RESET_SECONDS}'
TRIAL_RECONNECT_SECONDS = TRIAL_RESET_SECONDS + FASTBOOT_TIMEOUT


def trial_nonce():
    """Return a fresh non-zero 7-bit trial nonce (1..127) for SDAM2 trial acknowledgement."""
    return secrets.randbelow(STAGE0_SDAM_TRIAL_NONCE_MASK) + 1


def _decode_strict_b64(encoded, expected_len):
    try:
        raw = base64.b64decode(encoded, validate=True)
    except (ValueError, binascii.Error):
        return None
    if len(raw) != expected_len or base64.b64encode(raw).decode('ascii') != encoded:
        return None
    return raw


def trial_healthy(report, expected_nonce=None):
    """Require both cleared SDAM2 guard counters AND a matching macOS trial ack token.

    boot/installer/device emits:
      SDAM_B64=<8-byte base64>
      TRIAL_B64=<2-byte base64>
      CONSOLE
      <previous console log>

    Firmware Fastboot/terminal recovery (PianoBootTerminal.h) clears only the guard
    counters via stage0_sdam_guard_clear(); only macOS PianoBootMailbox clear-attempts
    sets STAGE0_SDAM_TRIAL_ACK_FLAG on the pending trial token.
    """
    lines = report.splitlines()
    if (len(lines) < 3 or not lines[0].startswith('SDAM_B64=') or
            not lines[1].startswith('TRIAL_B64=') or lines[2] != 'CONSOLE' or
            any(line.startswith(('SDAM_B64=', 'TRIAL_B64=')) for line in lines[3:])):
        return False
    raw = _decode_strict_b64(lines[0].removeprefix('SDAM_B64='), STAGE0_SDAM_BYTES)
    trial_raw = _decode_strict_b64(lines[1].removeprefix('TRIAL_B64='), STAGE0_SDAM_TRIAL_BYTES)
    if raw is None or trial_raw is None:
        return False
    # handoff.h stage0_sdam_guard_clear writes six literal zeros. An invalid
    # complement (e.g. 00 fe after a torn clear) is not evidence of success.
    # Bytes 0..1 are the independent one-shot request.
    if raw[2:] != bytes(STAGE0_SDAM_BYTES - 2):
        return False
    # Trial ack pair is [val, ~val] with ACK flag (bit 7) set and nonce in 1..127.
    if (trial_raw[0] ^ trial_raw[1]) != 0xFF:
        return False
    if (trial_raw[0] & STAGE0_SDAM_TRIAL_ACK_FLAG) == 0:
        return False
    nonce = trial_raw[0] & STAGE0_SDAM_TRIAL_NONCE_MASK
    if not (1 <= nonce <= STAGE0_SDAM_TRIAL_NONCE_MASK):
        return False
    if expected_nonce is not None and nonce != expected_nonce:
        return False
    return True


def restore_or_remove_trial_menu(esp, menu_path, *, has_toml, backup_menu_path=None, install_files=None):
    """Restore the backed-up unixnu.toml or remove the temporary trial menu with verified error propagation."""
    if has_toml:
        if install_files is not None:
            install_files([(backup_menu_path, menu_path)], esp.device)
        else:
            esp.install_files([(backup_menu_path, menu_path)])
    else:
        esp.remove([menu_path], verify=True)
