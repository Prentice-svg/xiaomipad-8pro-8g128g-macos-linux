#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Unit tests for tools/installer/npu_dsp.py and tools/boot-build-kc.py boot-args guard."""
import importlib.util
from pathlib import Path
import struct
import sys
import tempfile
import unittest

REPO = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(REPO / 'tools/installer'))
import npu_dsp  # noqa: E402


def make_hexagon_elf(machine=164, elf_class=1, elf_data=1, size=64) -> bytes:
    buf = bytearray(size)
    buf[0:4] = b'\x7fELF'
    buf[4] = elf_class
    buf[5] = elf_data
    struct.pack_into('<H', buf, 18, machine)
    return bytes(buf)


def load_boot_build_kc():
    spec = importlib.util.spec_from_file_location('boot_build_kc', REPO / 'tools/boot-build-kc.py')
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


class TestNpuDsp(unittest.TestCase):
    def test_valid_hexagon_elf(self):
        npu_dsp.check_hexagon_elf(make_hexagon_elf(), 'fastrpc_shell_unsigned_3')

    def test_rejects_bad_magic(self):
        with self.assertRaises(ValueError):
            npu_dsp.check_hexagon_elf(b'NOPE' + b'\x00' * 60, 'bad')

    def test_rejects_wrong_machine(self):
        with self.assertRaises(ValueError):
            npu_dsp.check_hexagon_elf(make_hexagon_elf(machine=183), 'arm64')

    def test_rejects_64bit_elf(self):
        with self.assertRaises(ValueError):
            npu_dsp.check_hexagon_elf(make_hexagon_elf(elf_class=2), 'elf64')

    def test_verify_staged_dir(self):
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            for name in npu_dsp.REQUIRED_FILES:
                (d / name).write_bytes(make_hexagon_elf(size=128))
            info = npu_dsp.verify_staged_dir(d)
            self.assertEqual(set(info.keys()), set(npu_dsp.REQUIRED_FILES))
            for meta in info.values():
                self.assertEqual(meta['bytes'], 128)
                self.assertEqual(len(meta['sha256']), 64)


class TestBootArgsGuard(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.mod = load_boot_build_kc()

    def test_full_args_pass(self):
        args = (
            'sheng-smp=1 data-persist=2 piano-boot-guard=180 '
            'piano-boot-guard-exec=WindowServer piano-reset-to=normal '
            'sm8750-dpu=2 sm8750-sensors=4 piano-power-policy=1 sm8750-sleep-wake=0x3'
        )
        self.mod.validate_persistent_boot_args(args, require_full=True)

    def test_truncated_args_rejected(self):
        truncated = 'sheng-smp=1 data-persist=2 sm8750-policy=2 sm8750-sleep=1'
        with self.assertRaises(ValueError) as ctx:
            self.mod.validate_persistent_boot_args(truncated, require_full=True)
        self.assertIn('piano-boot-guard', str(ctx.exception))
        self.assertIn('sm8750-dpu', str(ctx.exception))

    def test_allow_minimal_bypass(self):
        self.mod.validate_persistent_boot_args('sheng-smp=1', require_full=False)


if __name__ == '__main__':
    unittest.main()
