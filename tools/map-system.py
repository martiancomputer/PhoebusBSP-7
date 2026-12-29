#!/usr/bin/env python3
"""Lay out the embedded SquashFS as linear read-only sectors in one gzip member."""
import argparse
import gzip
from pathlib import Path
import struct
import zlib

SECTOR = 512
CHUNK = 120 * SECTOR
EMPTY = b'\x00\x00\x00\xff\xff'


def convert(image, system):
    header = bytearray(image[:64])
    magic, crc, _, length, _, _, payload_crc = struct.unpack_from('>7I', header)
    struct.pack_into('>I', header, 4, 0)
    if (magic != 0x27051956 or header[28:32] != bytes([5, 5, 2, 1])
            or length != len(image) - 64 or zlib.crc32(header) != crc
            or zlib.crc32(image[64:]) != payload_crc):
        raise ValueError('invalid gzip uImage')
    raw = gzip.decompress(image[64:])
    pos = raw.index(system)
    if (system[:4] != b'hsqs' or len(system) % 4096 or len(system) > 32 << 20
            or raw.find(system, pos + 1) >= 0):
        raise ValueError('expected one page-aligned SquashFS file')
    # Full flush resets the dictionary so the suffix can start independently.
    prefix = zlib.compressobj(9, zlib.DEFLATED, -15)
    data = prefix.compress(raw[:pos]) + prefix.flush(zlib.Z_FULL_FLUSH)
    # RFC 1952 FEXTRA holds the first sector, byte count and zero padding.
    # The 5-byte header of each stored block precedes its first sector.
    first = (64 + 12 + 12 + len(data) + 5 + 511) // 512
    extra = first * 512 - (64 + 12 + len(data) + 5)
    out = bytearray(struct.pack('<4BI2BH', 31, 139, 8, 4, 0, 2, 3, extra))
    out += struct.pack('<2sHII', b'P1', extra - 4, first, len(system))
    out += bytes(extra - 12) + data
    # Between runs, 100 empty stored blocks and six empty fixed-Huffman
    # blocks (10 bits each) leave 3 bits for the next stored header and
    # one alignment bit. With LEN and NLEN this is exactly one sector.
    gap = EMPTY * 100 + sum(2 << (10*i) for i in range(6)).to_bytes(8, 'little')
    for i in range(0, len(system), CHUNK):
        block = system[i:i+CHUNK]
        out += gap if i else b'\0'
        out += struct.pack('<HH', len(block), 65535-len(block))
        if len(out) + 64 != first*512 + i + i//CHUNK*512:
            raise ValueError('bad extent alignment')
        out += block
    out += zlib.compress(raw[pos+len(system):], 9, wbits=-15)
    out += struct.pack('<II', zlib.crc32(raw), len(raw))
    if gzip.decompress(out) != raw or len(out) + 64 > 397 * 126976:
        raise ValueError('payload round trip or volume capacity failure')
    struct.pack_into('>I', header, 12, len(out))
    struct.pack_into('>I', header, 24, zlib.crc32(out))
    struct.pack_into('>I', header, 4, zlib.crc32(header))
    return header + out


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    for arg in ('image', 'system', 'output'):
        parser.add_argument(arg, type=Path)
    args = parser.parse_args()
    result = convert(args.image.read_bytes(), args.system.read_bytes())
    with args.output.open('xb') as stream:
        stream.write(result)
