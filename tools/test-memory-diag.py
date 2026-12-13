#!/usr/bin/env python3
"""Test live-page accounting, boundary ownership, boot evidence and endian flags."""
from pathlib import Path
import importlib.util
import struct

path=Path(__file__).with_name('collect-memory-diag.py')
spec=importlib.util.spec_from_file_location('memory_diag',path)
module=importlib.util.module_from_spec(spec)
spec.loader.exec_module(module)
diag='''RTL9607C-MEMORY-1
page_size 4096
struct_page_size 36
managed_pages 8
policy live-PageReserved-not-stale-memblock; ranges-end-exclusive; shared-boundary-page-first-owner
object kernel-permanent 0x1000 0x2800 bytes=6144
object kernel-bss 0x4000 0x4800 bytes=2048
object struct-page-array 0x6000 0x7000 bytes=4096
object init-released-or-live 0x3000 0x4000 bytes=4096
reservation memblock 0x1000 0x4000 bytes=12288
reserved kernel-permanent 0x1000 0x3000 pages=2
reserved kernel-bss 0x4000 0x5000 pages=1
reserved struct-page-array 0x6000 0x7000 pages=1
reserved unattributed-boot-reservation 0x8000 0xa000 pages=2
owner_pages kernel-permanent 2
owner_pages kernel-bss 1
owner_pages struct-page-array 1
owner_pages unattributed-boot-reservation 2
totals physical=14 valid=14 invalid=0 reserved=6 managed=8 unaccounted=0 stale_memblock_nonreserved=1 unattributed=2
'''
boot='''[ 0.000000] memblock_alloc_try_nid: 3000 bytes align=0x20 nid=0 from=0x00000000 max_addr=0xffffffff alloc_hash+0x4/0x20
[ 0.000000] __memblock_reserve: [0x00008000-0x00008bb7] nid=0 flags=20 memblock_alloc_range_nid+0x4/0x20
[ 0.000000] __memblock_reserve: [0x00008800-0x00008fff] nid=0 flags=20 early_map+0x4/0x20
[ 0.000000] memblock_alloc_try_nid: 8 bytes align=0x20 nid=0 from=0x00000000 max_addr=0xffffffff unrelated+0x4/0x20
[ 0.000000] __memblock_reserve: [0x00009000-0x000093ff] nid=0 flags=20 other_boot+0x4/0x20
'''
words=[1<<32 if p in (1,2,4,6,8,9) else 0 for p in range(14)]
# NOPAGE is independent of RESERVED; it must not be counted as reserved.
words[13]=1<<20
flags=b''.join(struct.pack('>Q',word) for word in words)
report=module.build_report(diag,boot,'MemTotal: 32 kB\nSlab: 5 kB\n',flags)
assert report['accounting_ok'] and report['MemTotal_matches_managed']
assert report['kpageflags']['matches']
assert report['reserved_bytes']==6*4096
assert report['totals']['stale_memblock_nonreserved']==1
unknown=report['unattributed_ranges'][0]
assert unknown['pages_with_boot_evidence']==2 # overlapping requests don't double-count
assert unknown['allocation_evidence'][0]['request_context']['caller']=='alloc_hash+0x4/0x20'
assert 'request_context' not in unknown['allocation_evidence'][2] # size mismatch must stay unattributed
assert not module.build_report(diag,flags=flags,endian='little')['kpageflags']['matches']
assert not module.build_report(diag,meminfo='MemTotal: 31 kB\n')['MemTotal_matches_managed']
assert not module.build_report(diag.replace('managed=8 unaccounted=0','managed=7 unaccounted=1'))['accounting_ok']
for bad in [diag.replace('pages=2\nowner_pages','pages=3\nowner_pages'),
            diag.replace('0x4000 0x5000 pages=1','0x2000 0x3000 pages=1'),
            diag.replace('0x6000 0x7000 pages=1','0x6001 0x7001 pages=1')]:
    try:module.parse_diag(bad)
    except ValueError:pass
    else:raise AssertionError('bad diagnostic accepted')
try:module.build_report(diag,flags=b'bad')
except ValueError:pass
else:raise AssertionError('truncated kpageflags accepted')
assert not module.parse_boot('unrelated boot messages')
symbols='80001000 00001000 T code\n80001000 00001000 T code_alias\n80004000 00000800 b table\n80003000 00001000 T freed_init\n'
static=module.build_report(diag,symbols=symbols)['static_symbol_accounting']
assert static[0]['symbol_union_bytes']==4096 # aliases must not double count
assert static[0]['padding_or_unsized_bytes']==2048
assert static[1]['symbol_union_bytes']==2048
assert all(s['name']!='freed_init' for obj in static for s in obj['largest_symbols'])
# A page-aligned early pool in the middle of BSS was returned to the buddy.
split=diag.replace('0x4000 0x4800 bytes=2048','0x4000 0x7800 bytes=14336')
split=split.replace('reserved kernel-bss 0x4000 0x5000 pages=1',
                    'reserved kernel-bss 0x4000 0x5000 pages=1\nreserved kernel-bss 0x7000 0x8000 pages=1')
split=split.replace('owner_pages kernel-bss 1','owner_pages kernel-bss 2')
split=split.replace('physical=14 valid=14 invalid=0 reserved=6','physical=15 valid=15 invalid=0 reserved=7')
syms='80004000 00003800 b spanning\n80005000 00001000 b released\n80004000 00001000 b alias\n'
live=module.build_report(split,symbols=syms)['static_symbol_accounting'][1]
assert live['resident_bytes']==live['symbol_union_bytes']==6144
assert live['nonresident_bytes']==8192 and live['padding_or_unsized_bytes']==0
assert [(s['name'],s['live_bytes']) for s in live['largest_symbols']]==[('spanning',6144),('alias',4096)]
try:module.build_report(diag,flags=flags[:-8])
except ValueError:pass
else:raise AssertionError('missing last page of flags accepted')
print('PASS live reserved/managed reconciliation, stale-init exclusion, shared pages, overlapping boot origins, unrelated-call rejection, kpageflags RESERVED bit/endian and malformed captures')
