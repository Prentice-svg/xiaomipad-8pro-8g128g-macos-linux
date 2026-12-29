# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Read-only extraction and staging checks for SM8750 CDSP FastRPC userland ELFs from dsp_a/dsp_b.

The Xiaomi Pad 8 Pro (piano) stock dsp_a/dsp_b partitions use ext4 (not FAT), so PianoFastrpc's
built-in FAT reader returns ENOENT. Staging the three unsigned-PD ELFs from the device's own
partition into /private/var/piano/npu-dsp lets PianoFastrpc serve them via PF_LIBDIR_STAGED
without modifying the sealed read-only root volume or committing proprietary binaries.
"""
from __future__ import annotations

import hashlib
from pathlib import Path
import stat
import struct

STAGED_DIR = '/private/var/piano/npu-dsp'
DSP_SUBDIR = 'cdsp'
REQUIRED_FILES = (
    'fastrpc_shell_unsigned_3',
    'libc++.so.1',
    'libc++abi.so.1',
)
OPTIONAL_TEST_FILES = (
    'libsysmonquery_skel.so',
)
MAX_FILE_BYTES = 32 * 1024 * 1024
ELF_MAGIC = b'\x7fELF'
ELF_CLASS_32 = 1
ELF_DATA_LSB = 1
EM_HEXAGON = 164  # QUALCOMM DSP6


def check_hexagon_elf(data: bytes, name: str = '<blob>') -> None:
    """Validate that a staged CDSP library is a bounded 32-bit little-endian Hexagon ELF."""
    if not (52 <= len(data) <= MAX_FILE_BYTES):
        raise ValueError(f'{name}: invalid size {len(data)}')
    if data[:4] != ELF_MAGIC or data[4] != ELF_CLASS_32 or data[5] != ELF_DATA_LSB:
        raise ValueError(f'{name}: not a 32-bit little-endian ELF')
    machine = struct.unpack_from('<H', data, 18)[0]
    if machine != EM_HEXAGON:
        raise ValueError(f'{name}: unexpected ELF e_machine {machine} (expected {EM_HEXAGON})')


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open('rb') as f:
        while chunk := f.read(1024 * 1024):
            h.update(chunk)
    return h.hexdigest()


def verify_staged_dir(directory: Path, required=REQUIRED_FILES) -> dict[str, dict[str, object]]:
    """Verify every required CDSP ELF exists as a regular Hexagon ELF file and return metadata."""
    info = {}
    for name in required:
        path = directory / name
        st = path.lstat()
        if not stat.S_ISREG(st.st_mode):
            raise ValueError(f'{path}: not a regular file')
        data = path.read_bytes()
        check_hexagon_elf(data, name)
        info[name] = {
            'bytes': len(data),
            'sha256': hashlib.sha256(data).hexdigest(),
        }
    return info


def stage_from_partition(channel, partition_dev: str, local_dir: Path,
                         include_optional: bool = False) -> dict[str, dict[str, object]]:
    """Read-only mount dsp_a/dsp_b inside the RAM installer and pull CDSP ELFs into local_dir.

    Never writes to the source partition. Always unmounts before returning.
    """
    local_dir.mkdir(parents=True, exist_ok=True)
    mount_point = '/run/dsp_ro'
    files = list(REQUIRED_FILES) + (list(OPTIONAL_TEST_FILES) if include_optional else [])
    channel.run(f'mkdir -p {mount_point} && mount -o ro {partition_dev} {mount_point}')
    try:
        results = {}
        for name in files:
            remote = f'{mount_point}/{DSP_SUBDIR}/{name}'
            local = local_dir / name
            if name in OPTIONAL_TEST_FILES:
                exists = channel.run(f'test -f {remote} && echo YES || echo NO').strip()
                if exists != 'YES':
                    continue
            remote_sha = channel.run(f'sha256sum {remote}').strip().split()[0]
            channel.download(remote, local)
            actual_sha = sha256_file(local)
            if actual_sha != remote_sha:
                local.unlink(missing_ok=True)
                raise ValueError(f'{name}: sha256 mismatch (got {actual_sha}, expected {remote_sha})')
            check_hexagon_elf(local.read_bytes(), name)
            results[name] = {'bytes': local.stat().st_size, 'sha256': actual_sha}
        return results
    finally:
        try:
            channel.run(f'umount {mount_point} && rmdir {mount_point}')
        except Exception:
            pass
