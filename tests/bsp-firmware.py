#!/usr/bin/env python3
"""Firmware extraction and upgrade-payload regression checks."""
import importlib.util
from pathlib import Path
import tempfile

root = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location('bsp_firmware', root / 'tools/build-bsp-firmware.py')
module = importlib.util.module_from_spec(spec)
spec.loader.exec_module(module)
# Extraction's minimum-size bound also applies to fixture arrays.
valid = 'unsigned char fw[] = {' + ','.join(['0xaa'] * 32) + '};'
assert module.extract(valid, 'fw', 32) == b'\xaa' * 32
for invalid in (valid + valid, valid.replace('0xaa', '0x100', 1),
                valid.replace('0xaa', 'MACRO', 1), valid.replace('0xaa', '1+2', 1)):
    try:
        module.extract(invalid, 'fw', 32)
    except ValueError:
        pass
    else:
        raise AssertionError('unsafe initializer accepted')
with tempfile.TemporaryDirectory() as temporary:
    output = Path(temporary)
    built = module.build(root / 'sdk/vendor/realtek-wireless', output)
    assert module.verify(output, root / 'sdk/vendor/realtek-wireless') == built
    before = (output / 'bsp-firmware.json').read_bytes()
    module.build(root / 'sdk/vendor/realtek-wireless', output)
    assert (output / 'bsp-firmware.json').read_bytes() == before
    blob = output / built['files'][0]['path']
    data = bytearray(blob.read_bytes())
    data[-1] ^= 1
    blob.write_bytes(data)
    try:
        module.verify(output)
    except ValueError:
        pass
    else:
        raise AssertionError('corrupt firmware accepted')
print('PASS: strict extraction, reproducible manifests and corruption rejection')
