# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Pure update-transaction identity, parsing, and resume decision logic (no device I/O)."""
from dataclasses import dataclass
from enum import Enum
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
    """Accept 64-char ASCII hex digests (including uppercase) so callers can normalize with .lower().

    Internal cache/manifest producers (product_cache.py, release_manifest.py, installer-pack) emit and
    require lowercase; update transactions accept uppercase external BOOT.PREV.ID/manifest inputs and
    normalize every stored/compared digest to lowercase.
    """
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


def _is_valid_xid(value):
    return type(value) is int and value > 0


def _validate_xid_pair(pre_xid, target_xid):
    if pre_xid is None and target_xid is None:
        return None
    if not (_is_valid_xid(pre_xid) and _is_valid_xid(target_xid) and target_xid > pre_xid):
        raise ValueError(
            f'Invalid {UPDATE_TXN} checkpoint xid bounds: pre_xid={pre_xid!r}, target_xid={target_xid!r}'
        )
    return (pre_xid, target_xid)


def _extract_txn_xids(txn):
    if txn is None:
        return None
    has_pre = 'pre_xid' in txn
    has_target = 'target_xid' in txn
    if not has_pre and not has_target:
        return None
    if not (has_pre and has_target):
        raise ValueError(f'Invalid {UPDATE_TXN} checkpoint xid bounds on ESP')
    pre_xid = txn.get('pre_xid')
    target_xid = txn.get('target_xid')
    if not (_is_valid_xid(pre_xid) and _is_valid_xid(target_xid) and target_xid > pre_xid):
        raise ValueError(f'Invalid {UPDATE_TXN} checkpoint xid bounds on ESP')
    return (pre_xid, target_xid)


def _validate_checkpoint_proof(checkpoint_block, checkpoint_sha256, xids):
    if checkpoint_block is None and checkpoint_sha256 is None:
        return None
    if checkpoint_block is None or checkpoint_sha256 is None:
        raise ValueError(
            f'Invalid {UPDATE_TXN} checkpoint proof: '
            f'target_checkpoint_block={checkpoint_block!r}, target_checkpoint_sha256={checkpoint_sha256!r}'
        )
    if xids is None:
        raise ValueError(
            f'Invalid {UPDATE_TXN} checkpoint proof: '
            'target_checkpoint_block/target_checkpoint_sha256 require pre_xid/target_xid'
        )
    if not _is_valid_xid(checkpoint_block) or not is_sha256_hex(checkpoint_sha256):
        raise ValueError(
            f'Invalid {UPDATE_TXN} checkpoint proof: '
            f'target_checkpoint_block={checkpoint_block!r}, target_checkpoint_sha256={checkpoint_sha256!r}'
        )
    return (checkpoint_block, checkpoint_sha256.lower())


def _extract_txn_checkpoint(txn, xids):
    if txn is None:
        return None
    has_block = 'target_checkpoint_block' in txn
    has_sha = 'target_checkpoint_sha256' in txn
    if not has_block and not has_sha:
        return None
    if not (has_block and has_sha):
        raise ValueError(f'Invalid {UPDATE_TXN} checkpoint proof on ESP')
    if xids is None:
        raise ValueError(
            f'Invalid {UPDATE_TXN} checkpoint proof on ESP: requires pre_xid/target_xid'
        )
    block = txn.get('target_checkpoint_block')
    sha = txn.get('target_checkpoint_sha256')
    if not _is_valid_xid(block) or not is_sha256_hex(sha):
        raise ValueError(f'Invalid {UPDATE_TXN} checkpoint proof on ESP')
    return (block, sha.lower())


def _is_safe_esp_rel_path(value):
    if not isinstance(value, str) or not value:
        return False
    if value.startswith('/') or '\\' in value:
        return False
    if any(ord(ch) < 32 or ord(ch) == 127 for ch in value):
        return False
    return not any(seg in ('', '.', '..') for seg in value.split('/'))


def _validate_original_esp(original_esp):
    if original_esp is None:
        return None
    if not isinstance(original_esp, dict) or not original_esp:
        raise ValueError(f'Invalid {UPDATE_TXN} original_esp mapping on ESP')
    normalized = {}
    for rel, digest in original_esp.items():
        if not _is_safe_esp_rel_path(rel):
            raise ValueError(f'Invalid {UPDATE_TXN} original_esp path: {rel!r}')
        if digest is None:
            normalized[rel] = None
        elif is_sha256_hex(digest):
            normalized[rel] = digest.lower()
        else:
            raise ValueError(f'Invalid {UPDATE_TXN} original_esp digest for {rel!r}')
    return normalized


def make_update_txn(state, manifest, *, replace_system, previous_root_code=None,
                    pre_xid=None, target_xid=None, original_esp=None,
                    target_checkpoint_block=None, target_checkpoint_sha256=None):
    """Construct an UPDATE.TXN payload bound to the full target bundle identity."""
    if state not in UPDATE_TXN_STATES:
        raise ValueError(f'Invalid {UPDATE_TXN} state: {state!r}')
    xids = _validate_xid_pair(pre_xid, target_xid)
    checkpoint = _validate_checkpoint_proof(target_checkpoint_block, target_checkpoint_sha256, xids)
    norm_original_esp = _validate_original_esp(original_esp)
    ident = bundle_identity(manifest)
    txn = {
        'schema': UPDATE_TXN_SCHEMA,
        'state': state,
        'replace': bool(replace_system),
        'bundle_sha256': ident['bundle_sha256'],
        'target_version': ident['target_version'],
        'target_root_code_sha256': ident['target_root_code_sha256'],
        'previous_root_code_sha256': previous_root_code,
        'files': ident['files'],
    }
    if xids is not None:
        txn['pre_xid'], txn['target_xid'] = xids
    if checkpoint is not None:
        txn['target_checkpoint_block'], txn['target_checkpoint_sha256'] = checkpoint
    if norm_original_esp is not None:
        txn['original_esp'] = norm_original_esp
    return txn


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
    xids = _extract_txn_xids(parsed)
    checkpoint = _extract_txn_checkpoint(parsed, xids)
    result = {
        **parsed,
        'bundle_sha256': txn_bundle_sha.lower(),
        'target_root_code_sha256': txn_root_code.lower(),
        'files': norm_files,
    }
    if checkpoint is not None:
        result['target_checkpoint_block'], result['target_checkpoint_sha256'] = checkpoint
    if 'original_esp' in parsed:
        raw_original_esp = parsed.get('original_esp')
        if raw_original_esp is None:
            raise ValueError(f'Invalid {UPDATE_TXN} original_esp mapping on ESP')
        result['original_esp'] = _validate_original_esp(raw_original_esp)
    return result


class SystemAction(Enum):
    KEEP = 'keep'
    REPLACE = 'replace'
    ALREADY_COMMITTED = 'already_committed'


@dataclass(frozen=True)
class UpdateDecision:
    system_action: SystemAction
    drop_prev: bool
    resume_state: str | None
    skip_prepare_write: bool

    @property
    def replace_system(self):
        return self.system_action is SystemAction.REPLACE

    @property
    def is_resuming(self):
        return self.resume_state is not None

    def __post_init__(self):
        if not isinstance(self.system_action, SystemAction):
            raise ValueError(f'Invalid system_action: {self.system_action!r}')
        if self.replace_system and not self.drop_prev:
            raise ValueError('replace_system=True requires drop_prev=True')
        if self.replace_system and self.skip_prepare_write:
            raise ValueError('replace_system=True cannot set skip_prepare_write=True')
        if self.system_action is SystemAction.ALREADY_COMMITTED and (
            not self.is_resuming or not self.skip_prepare_write
        ):
            raise ValueError(
                'ALREADY_COMMITTED requires is_resuming=True and skip_prepare_write=True'
            )


def decide_update(*, system_differs, installed_root_code, target_root_code,
                  reinstall_system=False, txn=None, current_xid=None,
                  current_checkpoint_block=None, current_checkpoint_sha256=None):
    """Decide whether to replace APFS volumes and drop BOOT.PREV.* for this update run.

    Volume UUID equality alone (not system_differs) cannot prove an APFS replacement
    committed when the installed and target bundles share the same macOS base image.
    When resuming an incomplete transaction for this exact bundle:
      - POST_SYSTEM_COMMIT_STATES (SYSTEM_COMMITTED, ESP_COMMITTED, ESP_UPDATED, BOOT_A_UPDATED):
        - system_differs=True without --reinstall-system -> fail closed (ValueError).
        - system_differs=False with recorded (pre_xid, target_xid) and observed
          current_xid < target_xid (or missing/invalid) without --reinstall-system -> fail closed.
        - system_differs=False with current_xid == target_xid, recorded checkpoint proof,
          and missing or mismatched live checkpoint proof -> fail closed.
        - reinstall_system=True -> REPLACE, drop_prev=True, skip_prepare_write=False
          so a fresh PREPARED transaction records the new checkpoint bounds before APFS writes.
        - system_differs=False without --reinstall-system -> ALREADY_COMMITTED,
          preserve drop_prev from txn['replace'], skip_prepare_write=True.
      - PREPARED with replace=True, matching target_root_code_sha256, not reinstall_system:
        - not system_differs, valid (pre_xid, target_xid), current_xid == target_xid,
          and matching (target_checkpoint_block, target_checkpoint_sha256)
          -> proved committed: ALREADY_COMMITTED, drop_prev=True, skip_prepare_write=True.
        - not system_differs, valid (pre_xid, target_xid), current_xid == target_xid,
          but missing legacy checkpoint proof or mismatched/missing live checkpoint proof
          -> fail closed (ValueError).
        - not system_differs, valid (pre_xid, target_xid), current_xid == pre_xid
          -> proved NOT committed: REPLACE, drop_prev=True, skip_prepare_write=False.
        - not system_differs, legacy txn missing xids OR current_xid neither pre_xid nor target_xid
          (including None/invalid) -> fail closed (ValueError).
        - system_differs, valid (pre_xid, target_xid), current_xid == pre_xid
          -> proved NOT committed: REPLACE, drop_prev=True, skip_prepare_write=False.
        - system_differs, legacy txn missing xids
          -> old UUIDs visibly on disk: REPLACE, drop_prev=True, skip_prepare_write=False.
        - system_differs, valid (pre_xid, target_xid), current_xid != pre_xid
          -> contradictory/unexpected disk state: fail closed (ValueError).
    """
    if not is_sha256_hex(target_root_code):
        raise ValueError('Target root_code_sha256 is invalid')
    norm_target = target_root_code.lower()
    norm_installed = installed_root_code.lower() if is_sha256_hex(installed_root_code) else None
    resume_state = txn['state'] if txn is not None else None
    txn_replace = bool(txn and txn.get('replace'))
    xids = _extract_txn_xids(txn)
    checkpoint = _extract_txn_checkpoint(txn, xids)
    live_cp_block = current_checkpoint_block if _is_valid_xid(current_checkpoint_block) else None
    live_cp_sha = current_checkpoint_sha256.lower() if is_sha256_hex(current_checkpoint_sha256) else None
    live_checkpoint = (live_cp_block, live_cp_sha) if (
        live_cp_block is not None and live_cp_sha is not None
    ) else None
    post_commit = resume_state in POST_SYSTEM_COMMIT_STATES

    if post_commit:
        if system_differs:
            if not reinstall_system:
                raise ValueError(
                    f'{UPDATE_TXN} is {resume_state} but the installed APFS system still differs from '
                    'this bundle; verify disk state or re-run with --reinstall-system'
                )
            return UpdateDecision(
                system_action=SystemAction.REPLACE,
                drop_prev=True,
                resume_state=resume_state,
                skip_prepare_write=False,
            )
        if not reinstall_system and xids is not None:
            if not _is_valid_xid(current_xid) or current_xid < xids[1]:
                raise ValueError(
                    f'{UPDATE_TXN} is {resume_state} (target xid {xids[1]}) but the live APFS checkpoint '
                    f'is {current_xid!r}; verify disk state or re-run with --reinstall-system'
                )
            if current_xid == xids[1] and checkpoint is not None and live_checkpoint != checkpoint:
                raise ValueError(
                    f'{UPDATE_TXN} is {resume_state} (target xid {xids[1]}, checkpoint block {checkpoint[0]}) '
                    f'but the live APFS checkpoint does not match (block={current_checkpoint_block!r}); '
                    'verify disk state or re-run with --reinstall-system'
                )
        if reinstall_system:
            return UpdateDecision(
                system_action=SystemAction.REPLACE,
                drop_prev=True,
                resume_state=resume_state,
                skip_prepare_write=False,
            )
        return UpdateDecision(
            system_action=SystemAction.ALREADY_COMMITTED,
            drop_prev=txn_replace,
            resume_state=resume_state,
            skip_prepare_write=True,
        )

    txn_target = txn.get('target_root_code_sha256') if txn is not None else None
    txn_matches_target = is_sha256_hex(txn_target) and txn_target.lower() == norm_target
    if (resume_state == 'PREPARED' and txn.get('replace') is True and
            txn_matches_target and not reinstall_system):
        live_xid = current_xid if _is_valid_xid(current_xid) else None
        if not system_differs:
            if xids is None:
                raise ValueError(
                    f'{UPDATE_TXN} is PREPARED (replace=True) without checkpoint xid proof, so APFS '
                    'commit cannot be verified when volume UUIDs match; verify disk state or re-run '
                    'with --reinstall-system'
                )
            pre_xid, target_xid = xids
            if live_xid == target_xid:
                if checkpoint is None:
                    raise ValueError(
                        f'{UPDATE_TXN} is PREPARED (target_xid={target_xid}) without checkpoint block '
                        'and SHA-256 proof, so APFS commit cannot be verified when volume UUIDs match; '
                        'verify disk state or re-run with --reinstall-system'
                    )
                if live_checkpoint != checkpoint:
                    raise ValueError(
                        f'{UPDATE_TXN} is PREPARED (target_xid={target_xid}, checkpoint block {checkpoint[0]}) '
                        f'but the live APFS checkpoint does not match (block={current_checkpoint_block!r}), '
                        'so commit cannot be verified; verify disk state or re-run with --reinstall-system'
                    )
                return UpdateDecision(
                    system_action=SystemAction.ALREADY_COMMITTED,
                    drop_prev=True,
                    resume_state=resume_state,
                    skip_prepare_write=True,
                )
            if live_xid == pre_xid:
                return UpdateDecision(
                    system_action=SystemAction.REPLACE,
                    drop_prev=True,
                    resume_state=resume_state,
                    skip_prepare_write=False,
                )
            raise ValueError(
                f'{UPDATE_TXN} is PREPARED (pre_xid={pre_xid}, target_xid={target_xid}) but the live '
                f'APFS checkpoint is {current_xid!r}, so commit cannot be verified; verify disk state '
                'or re-run with --reinstall-system'
            )
        if xids is not None and live_xid != xids[0]:
            raise ValueError(
                f'{UPDATE_TXN} is PREPARED (pre_xid={xids[0]}, target_xid={xids[1]}) and the installed '
                f'APFS system still differs, but the live APFS checkpoint is {current_xid!r}; verify '
                'disk state or re-run with --reinstall-system'
            )
        return UpdateDecision(
            system_action=SystemAction.REPLACE,
            drop_prev=True,
            resume_state=resume_state,
            skip_prepare_write=False,
        )

    replace_system = bool(reinstall_system or system_differs or norm_installed != norm_target)
    drop_prev = bool(replace_system or txn_replace)
    return UpdateDecision(
        system_action=SystemAction.REPLACE if replace_system else SystemAction.KEEP,
        drop_prev=drop_prev,
        resume_state=resume_state,
        skip_prepare_write=False,
    )
