#!/usr/bin/env python3
import importlib.util
from pathlib import Path
import struct
import tempfile
import zlib
root = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location('kernel_image', root / 'tools/check-kernel-image.py')
module = importlib.util.module_from_spec(spec)
spec.loader.exec_module(module)
payload = b'test payload'
header = bytearray(struct.pack('>7I4B32s', 0x27051956, 0, 0, len(payload), 0x80001000, 0x81000000, zlib.crc32(payload), 5, 5, 2, 1, b'Linux-7.4.0-rc6'))
header[4:8] = struct.pack('>I', zlib.crc32(header))
with tempfile.TemporaryDirectory() as temporary:
    path = Path(temporary) / 'image'
    path.write_bytes(header + payload)
    assert module.verify(path, '7.4.0-rc6')['crc32_verified']
    for release, data in [('7.4.0-rc5', header + payload), ('7.4.0-rc6', header + payload + b'extra'), ('7.4.0-rc6', header + b'x' + payload[1:]), ('7.4.0-rc6', bytes(64) + payload)]:
        path.write_bytes(data)
        try:
            module.verify(path, release)
        except ValueError:
            pass
        else:
            raise AssertionError('invalid candidate accepted')
print('PASS: kernel identity, size, header and payload CRC rejection')
