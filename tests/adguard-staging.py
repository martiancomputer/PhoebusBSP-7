#!/usr/bin/env python3
"""Check the staging gate without fetching or executing a target binary."""
from pathlib import Path
import subprocess
import sys
import tempfile

gate = Path(__file__).resolve().parents[1] / 'tools/check-adguard.py'
with tempfile.TemporaryDirectory() as tmp:
    def accepted():
        return subprocess.run([sys.executable, str(gate), tmp],
                              capture_output=True).returncode == 0

    engine = Path(tmp) / 'usr/sbin/AdGuardHome'
    engine.parent.mkdir(parents=True)
    assert accepted()
    engine.write_bytes(b'wrong revision')
    assert not accepted()
    engine.unlink()
    engine.symlink_to('missing')
    assert not accepted()
    engine.unlink()
    engine.mkdir()
    assert not accepted()
print('PASS optional engine omission and rejection of substituted or invalid engine files')
