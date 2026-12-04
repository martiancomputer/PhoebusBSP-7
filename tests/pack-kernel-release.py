#!/usr/bin/env python3
"""Reject mixed-release modules before touching the prior rootfs stage."""
from pathlib import Path
import subprocess
import sys
import tempfile
root = Path(__file__).resolve().parents[1]
with tempfile.TemporaryDirectory() as temporary:
    base = Path(temporary)
    source, output = base / 'source', base / 'output'
    (source / 'etc').mkdir(parents=True)
    output.mkdir()
    sentinel = output / 'keep-existing-stage'
    sentinel.write_text('untouched')
    (source / 'init').write_text('#!/bin/sh\n')
    rescue = base / 'rescue'
    rescue.write_text('test')
    command = [sys.executable, str(root / 'tools/pack-ram-rootfs.py'), str(source), str(output), str(rescue)]
    def rejected(message):
        result = subprocess.run(command, capture_output=True, text=True)
        assert result.returncode != 0 and message in result.stderr, result.stderr
        assert sentinel.read_text() == 'untouched'
    rejected('Missing kernel release identity')
    (source / 'etc/kernel-release').write_text('7.4.0-rc6\n')
    rejected('Missing flow-cache module')
    module = source / 'lib/modules/7.4.0-rc6/kernel/drivers/net/ethernet/realtek/rtk_fc.ko'
    module.parent.mkdir(parents=True)
    module.write_bytes(b'\0vermagic=7.4.0-rc5 SMP\0')
    rejected('Module release mismatch')
    (source / 'etc/kernel-release').write_text('../escape\n')
    rejected('Invalid kernel release identity')
print('PASS: absent/mismatched modules rejected without changing previous stage')
