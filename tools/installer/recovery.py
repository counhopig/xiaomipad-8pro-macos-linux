# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Update rollback and Android restore backup verification helpers."""
from dataclasses import dataclass
import hashlib
import json
from pathlib import Path

from transaction import UPDATE_TXN


@dataclass(frozen=True)
class EspRollbackResult:
    """Outcome of rollback_update_esp distinguishing kept, restored, and unbacked ESP states."""
    restored_esp: bool
    restored_paths: tuple[str, ...]
    skipped_for_new_system: bool


def _sha256_file(path):
    with Path(path).open('rb') as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest()


def _need(condition, message):
    if not condition:
        raise ValueError(message)


def rollback_update_esp(*, esp, install_files, backed_up, drop_prev, clear_txn, channel=None, clear_sdam=False):
    """Restore backed-up ESP files when the system was not replaced, clear UPDATE.TXN, and optionally clear SDAM."""
    restored_paths = ()
    if drop_prev:
        skipped_for_new_system = True
    elif backed_up:
        install_files(backed_up, esp.device)
        restored_paths = tuple(rel for _, rel in backed_up)
        skipped_for_new_system = False
    else:
        skipped_for_new_system = False
    if clear_txn:
        esp.remove([UPDATE_TXN])
    if clear_sdam and channel is not None:
        channel.run('installer-device clear-sdam-guard')
    return EspRollbackResult(
        restored_esp=bool(restored_paths),
        restored_paths=restored_paths,
        skipped_for_new_system=skipped_for_new_system,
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
    _need(original.parts[:protected_count] == table.parts[:protected_count],
          'Protected partitions differ from backup')
    for name in triplet:
        path = backup / 'android' / (name + '.img')
        _need(path.stat().st_size == record['android'][name]['bytes'] and
              _sha256_file(path) == record['android'][name]['sha256'], 'Original Android triplet backup differs')
    return backup, record, original
