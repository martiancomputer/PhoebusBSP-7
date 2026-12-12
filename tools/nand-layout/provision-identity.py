#!/usr/bin/env python3
"""Bind migration receipts to the existing trust root and private calibration."""
import hashlib
from pathlib import Path
import sys
root=Path(sys.argv[1]);calibration=Path(sys.argv[2])
public=(root/'etc/rpk/root.pub').read_text().strip()
if len(public)!=64 or any(c not in '0123456789abcdef' for c in public):raise SystemExit('invalid trust root')
raw=calibration.read_bytes()
if not 0<len(raw)<=65536:raise SystemExit('invalid calibration input')
digest=hashlib.sha256((public+':'+hashlib.sha256(raw).hexdigest()).encode()).hexdigest()
(root/'etc/rpk/device').write_text(digest+'\n')
(root/'etc/rpk/board').write_text('rtl9607cv2\n')
(root/'etc/rpk/calibration').write_text(hashlib.sha256(raw).hexdigest()+'\n')
