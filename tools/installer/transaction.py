# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Pure update-transaction identity, parsing, and resume decision logic (no device I/O)."""
from dataclasses import dataclass
import hashlib
import json

UPDATE_TXN = 'EFI/DARWIN/UPDATE.TXN'
BOOT_PREV_ID = 'EFI/DARWIN/BOOT.PREV.ID'
UPDATE_TXN_SCHEMA = 1
UPDATE_TXN_STATES = (
    'PREPARED',
    'SYSTEM_COMMITTED',
    'ESP_COMMITTED',
    'ESP_UPDATED',
    'BOOT_A_UPDATED',
    'COMPLETE',
)
POST_SYSTEM_COMMIT_STATES = ('SYSTEM_COMMITTED', 'ESP_COMMITTED', 'ESP_UPDATED', 'BOOT_A_UPDATED')
REQUIRED_IDENTITY_ROLES = ('payload', 'version', 'uni_xnu_efi')
IDENTITY_FILE_ROLES = ('payload', 'version', 'uni_xnu_efi', 'ext4_dxe', 'stage0', 'uefi_esp', 'disk')
_HEX_CHARS = frozenset('0123456789abcdefABCDEF')


def is_sha256_hex(value):
    return isinstance(value, str) and len(value) == 64 and all(c in _HEX_CHARS for c in value)


def prev_id_compatible(prev_id_text, target_root_code_sha256):
    if prev_id_text is None or not is_sha256_hex(target_root_code_sha256):
        return False
    candidate = prev_id_text.strip()
    return is_sha256_hex(candidate) and candidate.lower() == target_root_code_sha256.lower()


def bundle_identity(manifest):
    """Build the canonical content identity covering version, root_code_sha256, and managed file digests."""
    if not isinstance(manifest, dict):
        raise ValueError('Bundle manifest must be a JSON object')
    version = manifest.get('version')
    if not isinstance(version, str) or not version:
        raise ValueError('Bundle manifest missing non-empty version')
    root_code = manifest.get('root_code_sha256')
    if not is_sha256_hex(root_code):
        raise ValueError('Bundle manifest missing valid root_code_sha256')
    raw_files = manifest.get('files')
    if not isinstance(raw_files, dict):
        raise ValueError('Bundle manifest missing files mapping')
    files = {}
    for role in IDENTITY_FILE_ROLES:
        if role not in raw_files:
            continue
        entry = raw_files[role]
        if not isinstance(entry, dict) or not is_sha256_hex(entry.get('sha256')):
            raise ValueError(f'Bundle manifest file entry {role!r} missing valid sha256')
        files[role] = entry['sha256'].lower()
    missing = [role for role in REQUIRED_IDENTITY_ROLES if role not in files]
    if missing:
        raise ValueError(f'Bundle manifest missing required file roles: {", ".join(missing)}')
    ident = {
        'target_version': version,
        'target_root_code_sha256': root_code.lower(),
        'files': files,
    }
    digest = hashlib.sha256(
        json.dumps(ident, sort_keys=True, separators=(',', ':')).encode('utf-8')
    ).hexdigest()
    return {**ident, 'bundle_sha256': digest}


def make_update_txn(state, manifest, *, replace_system, previous_root_code=None):
    """Construct an UPDATE.TXN payload bound to the full target bundle identity."""
    if state not in UPDATE_TXN_STATES:
        raise ValueError(f'Invalid {UPDATE_TXN} state: {state!r}')
    ident = bundle_identity(manifest)
    return {
        'schema': UPDATE_TXN_SCHEMA,
        'state': state,
        'replace': bool(replace_system),
        'bundle_sha256': ident['bundle_sha256'],
        'target_version': ident['target_version'],
        'target_root_code_sha256': ident['target_root_code_sha256'],
        'previous_root_code_sha256': previous_root_code,
        'files': ident['files'],
    }


def parse_update_txn(text, target_manifest):
    """Parse and validate UPDATE.TXN text against TARGET_MANIFEST.

    Returns None when the transaction is already COMPLETE; otherwise returns the
    validated transaction dict. Raises ValueError (fail-closed) on malformed
    JSON, invalid schema/state/types, or any bundle identity mismatch.
    """
    try:
        parsed = json.loads(text)
    except (ValueError, TypeError) as error:
        raise ValueError(f'Unreadable {UPDATE_TXN} on ESP: {error}') from error
    if (not isinstance(parsed, dict) or
            type(parsed.get('schema')) is not int or
            parsed.get('schema') != UPDATE_TXN_SCHEMA or
            parsed.get('state') not in UPDATE_TXN_STATES):
        raise ValueError(f'Invalid {UPDATE_TXN} state on ESP')
    if parsed['state'] == 'COMPLETE':
        return None
    if not isinstance(parsed.get('replace'), bool):
        raise ValueError(f'Invalid {UPDATE_TXN} replace flag on ESP')
    ident = bundle_identity(target_manifest)
    txn_version = parsed.get('target_version')
    txn_root_code = parsed.get('target_root_code_sha256')
    txn_files = parsed.get('files')
    mismatch_msg = 'An incomplete update transaction for another bundle is still present on the ESP'
    if (not isinstance(txn_version, str) or txn_version != ident['target_version'] or
            not is_sha256_hex(txn_root_code) or
            txn_root_code.lower() != ident['target_root_code_sha256']):
        raise ValueError(mismatch_msg)
    if (not isinstance(txn_files, dict) or not txn_files or
            not all(isinstance(k, str) and is_sha256_hex(v) for k, v in txn_files.items())):
        raise ValueError(f'Invalid {UPDATE_TXN} files manifest on ESP')
    norm_files = {k: v.lower() for k, v in txn_files.items()}
    if norm_files != ident['files']:
        raise ValueError(mismatch_msg)
    txn_bundle_sha = parsed.get('bundle_sha256')
    if not is_sha256_hex(txn_bundle_sha) or txn_bundle_sha.lower() != ident['bundle_sha256']:
        raise ValueError(mismatch_msg)
    return {
        **parsed,
        'bundle_sha256': txn_bundle_sha.lower(),
        'target_root_code_sha256': txn_root_code.lower(),
        'files': norm_files,
    }


@dataclass(frozen=True)
class UpdateDecision:
    replace_system: bool
    drop_prev: bool
    resume_state: str | None
    is_resuming: bool
    skip_prepare_write: bool


def decide_update(*, system_differs, installed_root_code, target_root_code,
                  reinstall_system=False, txn=None):
    """Decide whether to replace APFS volumes and drop BOOT.PREV.* for this update run.

    When resuming an incomplete transaction for this exact bundle:
      - If the transaction already reached SYSTEM_COMMITTED (or later):
        - If the APFS system already matches (not system_differs) and the user did
          not force --reinstall-system, return replace_system=False (zero APFS
          writes) while preserving drop_prev from txn['replace'].
        - If the APFS system unexpectedly still differs without --reinstall-system,
          fail closed rather than silently re-writing system volumes.
      - If the transaction is still PREPARED with replace=True and matches the
        target root code, power may have been lost after copy.sparse committed to
        APFS but before UPDATE.TXN advanced to SYSTEM_COMMITTED. When
        not system_differs and not reinstall_system, skip the duplicate APFS write
        (replace_system=False, drop_prev=True, skip_prepare_write=True) so main.py
        advances directly to SYSTEM_COMMITTED and completes the ESP update.
    """
    if not is_sha256_hex(target_root_code):
        raise ValueError('Target root_code_sha256 is invalid')
    norm_target = target_root_code.lower()
    norm_installed = installed_root_code.lower() if is_sha256_hex(installed_root_code) else None
    resume_state = txn['state'] if txn is not None else None
    is_resuming = txn is not None
    txn_replace = bool(txn and txn.get('replace'))
    post_commit = resume_state in POST_SYSTEM_COMMIT_STATES

    if post_commit:
        if system_differs:
            if not reinstall_system:
                raise ValueError(
                    f'{UPDATE_TXN} is {resume_state} but the installed APFS system still differs from '
                    'this bundle; verify disk state or re-run with --reinstall-system'
                )
            return UpdateDecision(
                replace_system=True,
                drop_prev=True,
                resume_state=resume_state,
                is_resuming=True,
                skip_prepare_write=True,
            )
        replace_system = bool(reinstall_system)
        drop_prev = bool(reinstall_system or txn_replace)
        return UpdateDecision(
            replace_system=replace_system,
            drop_prev=drop_prev,
            resume_state=resume_state,
            is_resuming=True,
            skip_prepare_write=True,
        )

    txn_target = txn.get('target_root_code_sha256') if txn is not None else None
    txn_matches_target = is_sha256_hex(txn_target) and txn_target.lower() == norm_target
    if (resume_state == 'PREPARED' and txn.get('replace') is True and
            txn_matches_target and not reinstall_system and not system_differs):
        return UpdateDecision(
            replace_system=False,
            drop_prev=True,
            resume_state=resume_state,
            is_resuming=True,
            skip_prepare_write=True,
        )

    replace_system = bool(reinstall_system or system_differs or norm_installed != norm_target)
    drop_prev = bool(replace_system or txn_replace)
    return UpdateDecision(
        replace_system=replace_system,
        drop_prev=drop_prev,
        resume_state=resume_state,
        is_resuming=is_resuming,
        skip_prepare_write=False,
    )
