#!/usr/bin/env python3
"""Add the vendor SDK's build variables without replacing upstream Kbuild."""
import argparse
from pathlib import Path

BLOCK = '''
# Realtek SDK in-tree paths; retain the upstream Makefile and release identity.
export KDIR := $(abs_srctree)
export NETDIR := $(abs_srctree)/drivers/net/ethernet/realtek
export APOLLODIR := $(NETDIR)/rtl86900
export SDKDIR := $(APOLLODIR)/sdk
'''


def prepare(tree):
    path = tree / 'Makefile'
    text = path.read_text()
    if BLOCK in text:
        return
    anchor = 'export srctree := $(if $(KBUILD_EXTMOD),$(abs_srctree),$(srcroot))\n'
    if text.count(anchor) != 1:
        raise ValueError('upstream Kbuild anchor changed; review integration')
    path.write_text(text.replace(anchor, anchor + BLOCK, 1))


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('tree', type=Path)
    args = parser.parse_args()
    prepare(args.tree)
