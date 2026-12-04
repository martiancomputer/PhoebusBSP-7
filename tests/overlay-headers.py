#!/usr/bin/env python3
import importlib.util
from pathlib import Path
import tempfile
root = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location('overlay_headers', root / 'tools/check-overlay-headers.py')
module = importlib.util.module_from_spec(spec)
spec.loader.exec_module(module)
with tempfile.TemporaryDirectory() as temporary:
    base = Path(temporary)
    for name in ('upstream', 'overlay'):
        (base / name / 'include/linux').mkdir(parents=True)
    upstream = base / 'upstream/include/linux/skbuff.h'
    overlay = base / 'overlay/include/linux/skbuff.h'
    upstream.write_text('#define EXISTING 1\n#define SKB_MAX_RX_HEADROOM (U16_MAX / 2)\n')
    overlay.write_text('#define EXISTING 1\n/* #define SKB_MAX_RX_HEADROOM ignored */\n')
    assert not module.check(base / 'upstream', base / 'overlay')
    overlay.write_text(upstream.read_text() + '#define VENDOR_EXTENSION 1\n')
    assert module.check(base / 'upstream', base / 'overlay')
print('PASS: missing upstream definition rejected; vendor additions retained')
