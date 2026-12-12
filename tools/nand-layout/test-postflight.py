#!/usr/bin/env python3
"""Exercise migration completion with fake devices, mounts and commands."""
from pathlib import Path
import hashlib
import os
import subprocess
import tempfile

source = Path(__file__).with_name('install.sh').read_text()
functions = source[source.index('find_system_ubi()'):source.index('if [ "$mode" = --resume ]')]
with tempfile.TemporaryDirectory() as directory:
    root = Path(directory)
    functions = functions.replace('/sys/class/ubi/', '$TEST_ROOT/ubi/')
    functions = functions.replace('/proc/mounts', '"$TEST_ROOT/mounts"')
    functions = functions.replace('state=/run/system-layout-install', 'state="$TEST_ROOT/state"')
    state = root / 'state'
    state.mkdir(mode=0o700)
    bundle = root / 'bundle'
    bundle.mkdir()
    (bundle / 'layout').write_text('fixture')
    digest = hashlib.sha256(b'fixture').hexdigest()
    (state / 'bundle.sha256').write_text(digest + '  -\n')
    protected = root / 'protected'
    protected.write_text('fixture boot/env')
    digest = hashlib.sha256(protected.read_bytes()).hexdigest()
    (state / 'protected.sha256').write_text(f'{digest}  {protected}\n')
    other = root / 'ubi/ubi0'
    other.mkdir(parents=True)
    (other / 'mtd_num').write_text('5\n')
    target = root / 'ubi/ubi3'
    target.mkdir()
    (target / 'mtd_num').write_text('2\n')
    mounts = root / 'mounts'
    mounts.write_text('ubi3:rootdata /mnt/system-migrate ubifs rw 0 0\n')
    prefix = r'''
set -eu
bundle="$TEST_ROOT/bundle"
index=2
stat() { echo 0:700; }
umount() {
    echo unmount >> "$TEST_ROOT/commands"
    [ "${FAIL:-}" != umount ] || return 1
    : > "$TEST_ROOT/mounts"
}
ubidetach() {
    [ "$*" = '-d 3 /dev/ubi_ctrl' ] || exit 7
    echo detach >> "$TEST_ROOT/commands"
    [ "${FAIL:-}" != detach ] || return 1
    rm "$TEST_ROOT/ubi/ubi3/mtd_num"
}
ubiformat() { echo 'unexpected format'; exit 9; }
tar() { echo 'unexpected extraction'; exit 9; }
'''
    def run(ok, fail=''):
        result = subprocess.run(['sh', '-c', prefix + functions + '\nfinish_install'],
                                env={**os.environ, 'TEST_ROOT': directory, 'FAIL': fail},
                                capture_output=True, text=True)
        assert (result.returncode == 0) == ok, (result.stdout, result.stderr)
        assert ('COMPLETE:' in result.stdout) == ok, result.stdout

    run(False)  # No stage receipt yet.
    assert not (root / 'commands').exists()
    (state / 'restored').touch()
    run(False, 'umount')
    assert (target / 'mtd_num').is_file()
    run(False, 'detach')
    assert not mounts.read_text()
    run(True)
    assert not (target / 'mtd_num').exists()
    assert (other / 'mtd_num').is_file()
    run(True)  # Already detached. Only the final hash check runs.
    protected.write_text('unexpected changed bytes')
    run(False)
    assert (root / 'commands').read_text().splitlines() == ['unmount', 'unmount', 'detach', 'detach']
print('PASS: unmount/detach retry, UBI index 3, unrelated device preserved, no format/re-extract, protected hash failure')
