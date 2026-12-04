#!/usr/bin/env python3
import importlib.util
from pathlib import Path
import tempfile
root = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location('prepare_kbuild', root / 'tools/prepare-kbuild.py')
module = importlib.util.module_from_spec(spec)
spec.loader.exec_module(module)
with tempfile.TemporaryDirectory() as temporary:
    tree = Path(temporary)
    path = tree / 'Makefile'
    original = 'VERSION = 7\nPATCHLEVEL = 4\nSUBLEVEL = 0\nEXTRAVERSION = -rc6\n' + 'export srctree := $(if $(KBUILD_EXTMOD),$(abs_srctree),$(srcroot))\n' + 'NEW_UPSTREAM_RULE := keep\n'
    path.write_text(original)
    module.prepare(tree)
    result = path.read_text()
    assert result.replace(module.BLOCK, '', 1) == original
    module.prepare(tree)
    assert path.read_text() == result
    path.write_text('different upstream Makefile\n')
    try:
        module.prepare(tree)
    except ValueError:
        pass
    else:
        raise AssertionError('changed anchor was silently accepted')
print('PASS: upstream release and rules preserved; injection idempotent')
