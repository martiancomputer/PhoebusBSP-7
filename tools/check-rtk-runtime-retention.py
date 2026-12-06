#!/usr/bin/env python3
"""Fail if a kernel candidate drops baseline opaque vendor-section symbols/exports.

This conservative link gate does not prove driver behavior. Missing symbols must
be reviewed as dead code, never silently excluded to make the check pass.
"""
from collections import Counter
from pathlib import Path
import argparse
import subprocess
import sys

SECTIONS = ('.iram-fwd', '.iram-rtkwlan', '.dram-rtkwlan')


def inventory(objdump, elf):
    text = subprocess.check_output([objdump, '-t', str(elf)], text=True)
    retained = Counter()
    exports = set()
    for line in text.splitlines():
        columns = line.split()
        if len(columns) < 4:
            continue
        name, section = columns[-1], columns[-3]
        if section in SECTIONS and ('F' in columns[1:-3] or 'O' in columns[1:-3]):
            retained[section, name] += 1
        if section == '__ksymtab' and name.startswith('__ksymtab_'):
            exports.add(name[len('__ksymtab_'):])
    headers = subprocess.check_output([objdump, '-h', str(elf)], text=True).splitlines()
    flags = {}
    sizes = {}
    for index, line in enumerate(headers[:-1]):
        columns = line.split()
        if len(columns) >= 3 and columns[1] in SECTIONS:
            section = columns[1]
            sizes[section] = int(columns[2], 16)
            flags[section] = set(headers[index+1].replace(',', '').split())
    return retained, exports, flags, sizes


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('baseline', type=Path)
    parser.add_argument('candidate', type=Path)
    parser.add_argument('--objdump', default='mips-buildroot-linux-gnu-objdump')
    args = parser.parse_args()
    before, exports, flags, sizes = inventory(args.objdump, args.baseline)
    after, new_exports, new_flags, new_sizes = inventory(args.objdump, args.candidate)
    errors = []
    if not exports or not before or any(section not in sizes for section in SECTIONS):
        print('FAIL: baseline lacks the expected kernel export/vendor section symbol inventory', file=sys.stderr)
        return 1
    for (section, name), count in sorted((before-after).items()):
        errors.append(f'missing vendor runtime symbol: {section} {name} ({count} instance(s))')
    for name in sorted(exports-new_exports):
        errors.append('missing kernel export: ' + name)
    for section in SECTIONS:
        if section not in sizes:
            continue
        for flag in ('ALLOC', 'CODE', 'DATA', 'READONLY'):
            if (flag in flags[section]) != (flag in new_flags.get(section, set())):
                errors.append(f'vendor section flag changed: {section} {flag}')
    if errors:
        print('\n'.join('FAIL: ' + error for error in errors), file=sys.stderr)
        return 1
    for section in SECTIONS:
        print(f'{section}: {sizes.get(section,0)} -> {new_sizes.get(section,0)} bytes; runtime flags retained')
    print(f'PASS: {sum(before.values())} opaque-section function/data symbols and '
          f'{len(exports)} kernel exports retained; hardware acceptance remains separate')
    return 0


if __name__ == '__main__':
    sys.exit(main())
