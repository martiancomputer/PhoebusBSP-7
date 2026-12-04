#!/usr/bin/env python3
"""Validate the legacy MIPS Linux image header and both CRCs before publication."""
import argparse
import hashlib
import json
from pathlib import Path
import struct
import zlib


def verify(path, release):
    with path.open('rb') as stream:
        header = stream.read(64)
        if len(header) != 64:
            raise ValueError('truncated legacy image header')
        magic, header_crc, timestamp, size, load, entry, data_crc = struct.unpack('>7I', header[:28])
        if magic != 0x27051956:
            raise ValueError('invalid legacy image magic')
        if zlib.crc32(header[:4] + b'\0' * 4 + header[8:]) != header_crc:
            raise ValueError('invalid legacy header CRC')
        if header[28:31] != bytes([5, 5, 2]) or header[31] not in (1, 3):
            raise ValueError('expected a gzip or LZMA MIPS Linux kernel image')
        name = header[32:64].split(b'\0', 1)[0].decode('ascii')
        if name != 'Linux-' + release:
            raise ValueError('kernel release does not match image header')
        if not 0 < size <= 64 * 1024 * 1024 or path.stat().st_size != size + 64:
            raise ValueError('invalid legacy payload length')
        if not 0x80000000 <= load < 0x82000000 or not 0x80000000 <= entry < 0x82000000:
            raise ValueError('unexpected load or entry address')
        crc = 0
        digest = hashlib.sha256(header)
        while chunk := stream.read(65536):
            crc = zlib.crc32(chunk, crc)
            digest.update(chunk)
        if crc != data_crc:
            raise ValueError('invalid payload CRC')
    return dict(kernel_release=release, image_bytes=size + 64, sha256=digest.hexdigest(),
                load_address=hex(load), entry_address=hex(entry), crc32_verified=True)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('image', type=Path)
    parser.add_argument('--release', required=True)
    args = parser.parse_args()
    print(json.dumps(verify(args.image, args.release), sort_keys=True, indent=2))
