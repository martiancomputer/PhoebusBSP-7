#!/usr/bin/env python3
"""Read-only staging gate against the last verified firmware feature baseline.

Run after rootfs construction and effective Kconfig resolution, before packing.
A pass proves retained files/tools/configuration, not runtime functionality.
"""
from pathlib import Path, PurePosixPath
import argparse
import json
import os
import re
import stat
import sys


def rooted_file(root, relative):
    """Resolve firmware symlinks inside root, never against the host root."""
    todo = list(PurePosixPath(relative).parts)
    parts = []
    links = 0
    while todo:
        part = todo.pop(0)
        if part in ('', '.', '/'):
            continue
        if part == '..':
            if not parts:
                raise ValueError('path escapes staging root')
            parts.pop()
            continue
        candidate = root.joinpath(*parts, part)
        info = candidate.lstat()
        if stat.S_ISLNK(info.st_mode):
            links += 1
            if links > 40:
                raise ValueError('symlink loop')
            target = os.readlink(candidate)
            if target.startswith('/'):
                parts = []
            todo = list(PurePosixPath(target).parts) + todo
        else:
            parts.append(part)
    final = root.joinpath(*parts)
    if not final.is_file():
        raise ValueError('not a regular file')
    return final


def check(root, config, manifest, baseline):
    errors = []
    # Historical staging trees included old kernel modules which the
    # packer omits. Check each required artifact in the booting release.
    release = None
    for name in baseline['regular_files']:
        try:
            if name.startswith('lib/modules/'):
                if release is None:
                    release = rooted_file(root, 'etc/kernel-release').read_text().strip()
                if not re.fullmatch(r'[0-9][a-zA-Z0-9._+-]*', release):
                    raise ValueError('invalid module release')
                name = 'lib/modules/' + release + '/' + name.split('/', 3)[3]
            rooted_file(root, name)
        except (OSError, ValueError):
            errors.append('baseline file missing or invalid: ' + name)
    for name in manifest['required_executables']:
        try:
            path = rooted_file(root, name)
            if not path.stat().st_mode & 0o111:
                raise ValueError('not executable')
        except (OSError, ValueError):
            errors.append('required executable missing or invalid: ' + name)
    actual = dict(re.findall(r'^(CONFIG_[A-Z0-9_]+)=(y|m)$', config.read_text(), re.M))
    disabled = set(manifest.get('board_disabled_kconfig', []))
    for symbol in disabled:
        if symbol in actual:
            errors.append(f'Unexpected board feature enabled: {symbol}')
    # GCC optimization is a mutually exclusive Kconfig choice. Require
    # the board's selected strategy and continue checking every feature.
    strategy = manifest.get('compiler_optimization')
    choices = {'CONFIG_CC_OPTIMIZE_FOR_PERFORMANCE', 'CONFIG_CC_OPTIMIZE_FOR_SIZE'}
    if strategy is not None and (strategy not in choices or
                                 {s for s in choices if s in actual} != {strategy} or
                                 actual.get(strategy) != 'y'):
        errors.append('Invalid compiler optimization selection')
    for symbol, before in baseline['kconfig_enabled'].items():
        if strategy is not None and symbol in choices:
            continue
        if symbol in disabled:
            continue
        after = actual.get(symbol, 'n')
        if after != before and not (before == 'm' and after == 'y'):
            errors.append(f'Kconfig regression: {symbol} {before} -> {after}')
    return errors


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--rootfs', type=Path, required=True)
    parser.add_argument('--config', type=Path, required=True, help='effective kernel .config')
    parser.add_argument('--manifest', type=Path, default=Path(__file__).resolve().parents[1] / 'docs/features/manifest.json')
    args = parser.parse_args()
    manifest = json.loads(args.manifest.read_text())
    baseline = json.loads((args.manifest.parent / manifest['baseline']).read_text())
    if manifest.get('schema') != 1 or baseline.get('schema') != 1:
        parser.error('unsupported feature manifest schema')
    errors = check(args.rootfs.resolve(), args.config, manifest, baseline)
    if errors:
        for error in errors:
            print('FAIL: ' + error, file=sys.stderr)
        return 1
    print(f"PASS: {len(baseline['regular_files'])} baseline files, "
          f"{len(manifest['required_executables'])} executable entrypoints and "
          f"{len(set(baseline['kconfig_enabled']) - set(manifest.get('board_disabled_kconfig', [])))} baseline Kconfig requirements checked "
          f"from {baseline['release']}; hardware acceptance remains separate")
    return 0


if __name__ == '__main__':
    sys.exit(main())
