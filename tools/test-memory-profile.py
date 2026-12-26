#!/usr/bin/env python3
"""Check the diagnostic image gate and parsers without connecting to a board."""
import gzip
import importlib.util
import lzma
from pathlib import Path
import struct
import tempfile
import unittest
import zlib


def load(stem):
    path = Path(__file__).with_name(stem + '.py')
    spec = importlib.util.spec_from_file_location(stem, path)
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


check = load('check-memory-profile')
profile = load('profile-router-memory')


def payload(missing=None, extra=b''):
    conf = b''.join(f'CONFIG_{key}=y\n'.encode() for key in check.REQUIRED if key != missing)
    conf += b'CONFIG_CMDLINE="' + check.BOOT_ARGS + b'"\n' + extra
    return (b'IKCFG_ST' + gzip.compress(conf) + b'IKCFG_ED' + check.BOOT_ARGS +
            b'\0sysctl.vm.mem_profiling\0page_owner\0allocinfo\0page_owner_stacks\0show_stacks\0')


class ProfileTests(unittest.TestCase):
    def test_packaging(self):
        with tempfile.TemporaryDirectory() as d:
            f = Path(d) / 'test.img'
            for algorithm, data in [(1, gzip.compress(payload())),
                                    (3, lzma.compress(payload(), format=lzma.FORMAT_ALONE))]:
                h = bytearray(struct.pack('>7I4B32s', 0x27051956, 0, 0, len(data),
                                          0x80001000, 0x80001000, zlib.crc32(data),
                                          5, 5, 2, algorithm, b'Linux-test'))
                struct.pack_into('>I', h, 4, zlib.crc32(h))
                f.write_bytes(h + data)
                check.verify_image(f)
                f.write_bytes(h + data[:-1] + bytes([data[-1] ^ 1]))
                with self.assertRaisesRegex(ValueError, 'CRC'):
                    check.verify_image(f)

    def test_missing_support(self):
        for key in check.REQUIRED:
            with self.subTest(key=key), self.assertRaisesRegex(ValueError, key):
                check.verify_payload(payload(missing=key))

    def test_no_override(self):
        with self.assertRaisesRegex(ValueError, 'CMDLINE_OVERRIDE'):
            check.verify_payload(payload(extra=b'CONFIG_CMDLINE_OVERRIDE=y\n'))

    def test_command_line_not_linked(self):
        with self.assertRaisesRegex(ValueError, 'linked marker'):
            check.verify_payload(payload().replace(b'page_owner=on', b'page_owner=off'))

    def test_allocation_sites(self):
        rows = ['allocinfo - version: 2.0', '# <size> <calls> <tag info>',
                '  4096  2  example.c:20 fn:rx accurate:no', ' -4 1 ignored']
        self.assertEqual(list(profile.sites(rows)), [(4096, 2, 'example.c:20 fn:rx accurate:no')])

    def test_slab_accounting(self):
        raw = ('Slab: 48 kB\nslabinfo - version: 2.1\n# name\n'
               'cache 5 8 4096 4 4 : tunables 0 0 0 : slabdata 1 2 0\n')
        sample = profile.counters(raw)
        self.assertEqual(sample['cache_pages_kib'], 32)
        self.assertEqual(sample['slab_outside_caches_kib'], 16)
        rows = [(4, ('___kmalloc_large_node+0x14', '__kmalloc_large_node_noprof+0x20')),
                (8, ('alloc_slab_page+0x10',)), (12, ('__page_frag_alloc_align',))]
        self.assertEqual(profile.owner_summary(rows), 16)

    def test_grouped_page_stacks(self):
        rows = [' alloc_pages+0x1/0x10', ' receive+0x2/0x20', 'nr_base_pages: 128',
                '', ' other', 'nr_base_pages: 3', '', ' incomplete']
        self.assertEqual(list(profile.stacks(rows)),
                         [(128, ('alloc_pages+0x1/0x10', 'receive+0x2/0x20')), (3, ('other',))])


if __name__ == '__main__':
    unittest.main()
