#!/usr/bin/env python3
"""Extract the BSP's exact wireless firmware; never substitute upstream blobs."""
import argparse
import hashlib
import json
from pathlib import Path
import re

G6 = 'g6_wifi_driver/phl/hal_g6/mac/fw_ax/rtl8192xb/hal8192xb_fw.c'
BLOBS = (
    (G6, 'array_8192xb_u1_ap', 'realtek/rtl8192xb/RTL8192XBfw_ap_u1.bin', 402256),
    (G6, 'array_8192xb_u2_ap', 'realtek/rtl8192xb/RTL8192XBfw_ap_u2.bin', 402336),
    ('rtl8192cd/data_rtl8192Ffw.c', 'data_rtl8192Ffw', 'realtek/rtl8192f/rtl8192f-ap.bin', None),
    ('rtl8192cd/data_rtl8192FfwMP.c', 'data_rtl8192FfwMP', 'realtek/rtl8192f/rtl8192f-mp.bin', None),
)


def extract(source, symbol, expected=None):
    # Deliberately accept literal byte arrays only. Expressions, macros and
    # duplicate definitions must be reviewed rather than silently evaluated.
    clean = re.sub(r'/\*.*?\*/|//[^\n]*', '', source, flags=re.S)
    matches = list(re.finditer(r'\b' + re.escape(symbol) + r'\s*\[\s*\]\s*=\s*\{([^}]*)\}\s*;', clean, re.S))
    if len(matches) != 1:
        raise ValueError(f'{symbol}: expected exactly one literal array')
    tokens = matches[0][1].strip().rstrip(',').split(',')
    if not tokens or any(not re.fullmatch(r'\s*0[xX][0-9a-fA-F]{1,2}\s*', t) for t in tokens):
        raise ValueError(f'{symbol}: unsupported byte initializer')
    data = bytes(int(t.strip(), 16) for t in tokens)
    if expected is not None and len(data) != expected:
        raise ValueError(f'{symbol}: unexpected firmware length')
    if not 32 <= len(data) <= 2 * 1024 * 1024:
        raise ValueError(f'{symbol}: invalid firmware length')
    return data


def build(vendor, output):
    prepared = []
    records = []
    # Validate all inputs before publishing any payload.
    for relative, symbol, filename, size in BLOBS:
        source = (vendor / relative).read_bytes()
        data = extract(source.decode('ascii'), symbol, size)
        prepared.append((filename, data))
        records.append(dict(path=filename, size=len(data), sha256=hashlib.sha256(data).hexdigest(),
                            source=relative, symbol=symbol, source_sha256=hashlib.sha256(source).hexdigest()))
    output.mkdir(parents=True, exist_ok=True)
    for filename, data in prepared:
        path = output / filename
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(data)
        path.chmod(0o644)
    manifest = dict(format=1, board='rtl9607cv2', origin='BSP vendor snapshot', files=records)
    (output / 'bsp-firmware.json').write_text(json.dumps(manifest, sort_keys=True, indent=2) + '\n')
    # Preserve available source notices verbatim; do not invent a firmware license.
    notices = []
    for relative in dict.fromkeys(item[0] for item in BLOBS):
        text = (vendor / relative).read_text('ascii')
        header = re.match(r'\s*(/\*.*?\*/)', text, re.S)
        notices.append(relative + '\n' + (header[1] if header else 'No license notice in this source file; redistribution requires review.'))
    (output / 'bsp-firmware-NOTICES.txt').write_text('\n\n'.join(notices) + '\n')
    return manifest


def verify(output, vendor=None):
    manifest = json.loads((output / 'bsp-firmware.json').read_text())
    expected = {entry[2] for entry in BLOBS}
    if manifest.get('format') != 1 or manifest.get('board') != 'rtl9607cv2':
        raise ValueError('invalid firmware manifest identity')
    files = manifest['files']
    if len(files) != len(expected) or {entry['path'] for entry in files} != expected:
        raise ValueError('firmware manifest inventory mismatch')
    definitions = {item[2]: item for item in BLOBS}
    for entry in files:
        if vendor is not None:
            relative, symbol, _, size = definitions[entry['path']]
            source = (vendor / relative).read_bytes()
            paired = extract(source.decode('ascii'), symbol, size)
            if (entry.get('source') != relative or entry.get('symbol') != symbol or
                entry.get('source_sha256') != hashlib.sha256(source).hexdigest() or
                entry['sha256'] != hashlib.sha256(paired).hexdigest()):
                raise ValueError('firmware does not match current driver source: ' + entry['path'])
        data = (output / entry['path']).read_bytes()
        if len(data) != entry['size'] or hashlib.sha256(data).hexdigest() != entry['sha256']:
            raise ValueError('firmware content mismatch: ' + entry['path'])
    return manifest


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--vendor', type=Path)
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--verify', action='store_true')
    args = parser.parse_args()
    if not args.verify and args.vendor is None:
        parser.error('--vendor is required for extraction')
    result = verify(args.output, args.vendor) if args.verify else build(args.vendor, args.output)
    print(f"Verified {len(result['files'])} BSP firmware blobs, {sum(x['size'] for x in result['files'])} bytes")
