# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Update rollback and Android restore backup verification helpers."""
from dataclasses import dataclass, replace
import hashlib
import json
from pathlib import Path
import shlex

from transaction import UPDATE_TXN


@dataclass(frozen=True)
class EspRollbackResult:
    """Outcome of rollback_update_esp distinguishing kept, restored, and incomplete ESP states."""
    restored_esp: bool
    restored_paths: tuple[str, ...]
    skipped_for_new_system: bool
    complete: bool = True
    unrestored_paths: tuple[str, ...] = ()
    removed_paths: tuple[str, ...] = ()
    recovered_from_prev: tuple[str, ...] = ()


def _sha256_file(path):
    with Path(path).open('rb') as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest()


def _esp_sha256(esp, rel):
    if not esp.exists(rel):
        return None
    remote = shlex.quote(f'{esp.mountpoint}/{rel}')
    return esp.channel.run(f'sha256sum {remote}').split()[0].lower()


def _need(condition, message):
    if not condition:
        raise ValueError(message)


def rollback_update_esp(*, esp, install_files, backed_up, drop_prev, clear_txn,
                        channel=None, clear_sdam=False, original_esp=None,
                        is_resuming=False, esp_prev_map=None):
    """Restore ESP files to original_esp when the system was not replaced.

    Never applies a partial mixed-version rollback or deletes UPDATE.TXN when
    earlier-run ESP mutations cannot be fully recovered and verified.
    """
    restored_paths = ()
    recovered_from_prev = ()
    removed_paths = ()
    unrestored_paths = ()
    skipped_for_new_system = False
    complete = True

    if drop_prev:
        skipped_for_new_system = True
    elif original_esp is not None:
        backup_by_rel = {rel: Path(local) for local, rel in backed_up}
        prev_by_rel = esp_prev_map or {}
        to_restore = []
        to_recover_prev = []
        to_remove = []
        unrestored = []
        with esp.mount_ro():
            for rel, orig_sha in original_esp.items():
                live_sha = _esp_sha256(esp, rel)
                if live_sha == orig_sha:
                    continue
                if orig_sha is None:
                    to_remove.append(rel)
                    continue
                local_path = backup_by_rel.get(rel)
                if local_path is not None and local_path.is_file() and _sha256_file(local_path) == orig_sha:
                    to_restore.append((local_path, rel, orig_sha))
                    continue
                prev_rel = prev_by_rel.get(rel)
                if prev_rel and _esp_sha256(esp, prev_rel) == orig_sha:
                    to_recover_prev.append((prev_rel, rel, orig_sha))
                    continue
                unrestored.append(rel)
        if unrestored:
            complete = False
            unrestored_paths = tuple(unrestored)
        else:
            if to_restore:
                install_files([(local_path, rel) for local_path, rel, _ in to_restore], esp.device)
            if to_recover_prev or to_remove:
                with esp.mount_rw():
                    for prev_rel, rel, orig_sha in to_recover_prev:
                        q_prev = shlex.quote(f'{esp.mountpoint}/{prev_rel}')
                        q_dst = shlex.quote(f'{esp.mountpoint}/{rel}')
                        q_dst_new = shlex.quote(f'{esp.mountpoint}/{rel}.NEW')
                        esp.channel.run(
                            f'cp {q_prev} {q_dst_new} && sync && mv {q_dst_new} {q_dst} && sync'
                        )
                        _need(_esp_sha256(esp, rel) == orig_sha, f'{rel} rollback readback mismatch')
                    if to_remove:
                        esp.remove(to_remove, mount=False, verify=True)
            if to_restore or to_recover_prev or to_remove:
                with esp.mount_ro():
                    for _, rel, orig_sha in to_restore:
                        _need(_esp_sha256(esp, rel) == orig_sha, f'{rel} rollback readback mismatch')
                    for _, rel, orig_sha in to_recover_prev:
                        _need(_esp_sha256(esp, rel) == orig_sha, f'{rel} rollback readback mismatch')
                    for rel in to_remove:
                        _need(not esp.exists(rel), f'{rel} rollback removal mismatch')
            restored_paths = tuple(
                [rel for _, rel, _ in to_restore] + [rel for _, rel, _ in to_recover_prev]
            )
            recovered_from_prev = tuple(rel for _, rel, _ in to_recover_prev)
            removed_paths = tuple(to_remove)
    elif is_resuming:
        complete = False
    elif backed_up:
        install_files(backed_up, esp.device)
        restored_paths = tuple(rel for _, rel in backed_up)

    if clear_txn and complete:
        esp.remove([UPDATE_TXN])
    if clear_sdam and channel is not None:
        channel.run('installer-device clear-sdam-guard')
    return EspRollbackResult(
        restored_esp=bool(restored_paths or removed_paths),
        restored_paths=restored_paths,
        skipped_for_new_system=skipped_for_new_system,
        complete=complete,
        unrestored_paths=unrestored_paths,
        removed_paths=removed_paths,
        recovered_from_prev=recovered_from_prev,
    )


def validate_restore_backup(*, backup_dir, serial, table, protected_count, triplet, parse_table, validate_table):
    """Validate saved backup.json, GPT table/bin, and original Android boot triplet before restore."""
    backup = Path(backup_dir).resolve()
    record = json.loads((backup / 'backup.json').read_text())
    _need(record['serial'] == serial and record['disk_guid'] == table.guid,
          'Backup belongs to a different tablet or disk')
    _need(_sha256_file(backup / 'table.txt') == record['table_sha256'] and
          _sha256_file(backup / 'gpt.bin') == record['gpt_sha256'], 'GPT backup differs from saved record')
    original = parse_table((backup / 'table.txt').read_text())
    validate_table(original)
    saved, live = original.parts[:protected_count], table.parts[:protected_count]
    if saved != live:
        # Boot control can swap type GUIDs and update flags on protected A/B pairs.
        # Diagnose only those changes. Every mismatch still blocks both restore paths.
        slot_change = len(saved) == len(live) and all(
            old == new or (old.name.endswith(('_a', '_b')) and
                           replace(old, kind=new.kind, flags=new.flags) == new)
            for old, new in zip(saved, live))
        _need(not slot_change, 'Slot metadata changed since backup, possibly after an Android OTA. '
              'The saved boot images may no longer match HyperOS. Restore stopped before writing.')
        raise ValueError('Protected partitions differ from backup')
    for name in triplet:
        path = backup / 'android' / (name + '.img')
        _need(path.stat().st_size == record['android'][name]['bytes'] and
              _sha256_file(path) == record['android'][name]['sha256'], 'Original Android triplet backup differs')
    return backup, record, original
