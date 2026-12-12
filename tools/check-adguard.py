#!/usr/bin/env python3
"""Verify the reviewed upstream engine even when reusing a staged rootfs."""
import argparse
import hashlib
import pathlib
import stat

# Upstream fixes: GHSA-5fg6-wrq4-w5gh (0.107.73), GHSA-xgx4-4h9w-53pv
# (0.107.75), GHSA-73vv-3434-p64c (0.107.76). The reviewed v1.0.2
# linux_mips_softfloat binary includes dnsproxy v0.87.0.
EXPECTED = '8a0846e5319276ac13ae5924a85dac42333fd54046078c61c0d6862b5dabbf07'
cli=argparse.ArgumentParser(description=__doc__)
cli.add_argument('root',type=pathlib.Path)
args=cli.parse_args()
binary=args.root/'usr/sbin/AdGuardHome'
if not binary.exists() and not binary.is_symlink():
    print('AdGuard Home engine omitted')
else:
    if not stat.S_ISREG(binary.lstat().st_mode) or binary.resolve()!=args.root.resolve()/'usr/sbin/AdGuardHome':
        raise SystemExit('Unexpected AdGuard Home staging path')
    with binary.open('rb') as f:
        if hashlib.file_digest(f,'sha256').hexdigest()!=EXPECTED:
            raise SystemExit('Unreviewed AdGuard Home executable in staging')
    print('AdGuard Home v1.0.2 MIPS engine verified')
