#!/usr/bin/env python3
"""Unprivileged test of complete extents and tmpfs accounting with a real BSP image."""
from pathlib import Path
from importlib.util import spec_from_file_location, module_from_spec
import gzip
import hashlib
import os
import struct
import sys
import tempfile
import zlib

spec = spec_from_file_location('layout', Path(__file__).with_name('map-system.py'))
layout = module_from_spec(spec)
spec.loader.exec_module(layout)
firmware, system, helper = map(Path, sys.argv[1:4])
source = firmware.read_bytes()
sq = system.read_bytes()
converted = layout.convert(source, sq)
assert gzip.decompress(source[64:]) == gzip.decompress(converted[64:])
h = bytearray(converted[:64])
crc = struct.unpack_from('>I',h,4)[0]
h[4:8] = bytes(4)
assert zlib.crc32(h) == crc
assert zlib.crc32(converted[64:]) == struct.unpack_from('>I',h,24)[0]


def compare(image, original):
    first, n = struct.unpack_from('<II', image, 80)
    if n != len(original) or first == 0 or first >= 131072:
        return False
    for i in range(0,n,61440):
        pos = 512*(first + (i//61440)*121)
        length = min(n-i,61440)
        if image[pos:pos+length] != original[i:i+length]:
            return False
    return True


assert compare(converted,sq)
first = 512*struct.unpack_from('<I', converted,80)[0]
for off in [80,84,first,first+61439,first+61952,first+len(sq)-1+(len(sq)-1)//61440*512]:
    converted[off] ^= 1
    assert not compare(converted,sq)
    converted[off] ^= 1
assert not compare(converted[:first+len(sq)-1],sq)
for index in (4,len(source)-1):
    altered = bytearray(source)
    altered[index] ^= 1
    try:
        layout.convert(altered,sq)
    except ValueError:
        continue
    raise AssertionError('bad input CRC accepted')
print('PASS gzip round trip, CRCs, complete sector comparison, damaged and truncated images')

# Measure allocated tmpfs blocks on this host. Do not count ordinary
# cached pages or report this as a measurement of live router memory.
with tempfile.TemporaryDirectory(dir='/tmp') as d:
    f = Path(d)/'system.sqfs'
    f.write_bytes(sq)
    fd = os.open(f,os.O_RDONLY)
    allocated = os.fstat(fd).st_blocks*512
    assert allocated >= len(sq)
    mapper = Path(d)/'system-map'
    mapper.write_bytes(helper.read_bytes())
    overhead = mapper.stat().st_blocks*512
    assert compare(converted,f.read_bytes())
    f.unlink()
    assert os.fstat(fd).st_blocks*512 == allocated
    os.close(fd)
    print(f'tmpfs source {allocated} bytes, new helper {overhead} bytes, net file reduction {allocated-overhead} bytes')
    assert allocated-overhead > (10 << 20)
print('SquashFS SHA-256',hashlib.sha256(sq).hexdigest())
