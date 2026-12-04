#!/usr/bin/env python3
"""Catch lost upstream macro additions before compiling vendor header overlays.

This is a targeted regression guard, not a complete semantic/API compatibility
proof. Function-body changes still require release-to-release source review.
"""
import argparse
from pathlib import Path
import re
import sys


def macros(text):
    text = re.sub(r'/\*.*?\*/|//[^\n]*', '', text, flags=re.S)
    return set(re.findall(r'^\s*#\s*define\s+(\w+)', text, re.M))


def check(pristine, overlay):
    relative = Path('include/linux/skbuff.h')
    missing = macros((pristine / relative).read_text()) - macros((overlay / relative).read_text())
    if missing:
        print(f'{relative}: overlay drops upstream macros: ' + ', '.join(sorted(missing)), file=sys.stderr)
        return False
    return True


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('pristine', type=Path)
    parser.add_argument('overlay', type=Path)
    args = parser.parse_args()
    if not check(args.pristine, args.overlay):
        raise SystemExit(1)
    print('PASS: skb overlay retains upstream macro definitions')
