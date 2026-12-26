#!/usr/bin/env python3
"""Verify packaging rejects feature removals without touching a real rootfs."""
from pathlib import Path
import importlib.util
import tempfile

spec = importlib.util.spec_from_file_location('guard', Path(__file__).with_name('check-feature-preservation.py'))
guard = importlib.util.module_from_spec(spec)
spec.loader.exec_module(guard)
with tempfile.TemporaryDirectory() as directory:
    root = Path(directory)
    (root / 'bin').mkdir()
    program = root / 'bin/program'
    program.write_text('program')
    program.chmod(0o755)
    (root / 'bin/alias').symlink_to('/bin/program')
    config = root / 'config'
    config.write_text('CONFIG_BASE=y\nCONFIG_MODULE=m\n')
    manifest = {'required_executables': ['bin/alias']}
    baseline = {'regular_files': ['bin/program'], 'kconfig_enabled': {'CONFIG_BASE': 'y', 'CONFIG_MODULE': 'm'}}
    assert not guard.check(root, config, manifest, baseline)
    config.write_text('CONFIG_BASE=y\nCONFIG_MODULE=y\n')
    assert not guard.check(root, config, manifest, baseline)
    config.write_text('CONFIG_BASE=m\nCONFIG_MODULE=y\n')
    assert any('CONFIG_BASE y -> m' in x for x in guard.check(root, config, manifest, baseline))
    config.write_text('CONFIG_MODULE=m\n')
    assert any('CONFIG_BASE y -> n' in x for x in guard.check(root, config, manifest, baseline))
    config.write_text('CONFIG_BASE=y\nCONFIG_MODULE=m\n')
    opt = dict(manifest, compiler_optimization='CONFIG_CC_OPTIMIZE_FOR_SIZE')
    old = dict(baseline, kconfig_enabled=dict(baseline['kconfig_enabled'],
                                              CONFIG_CC_OPTIMIZE_FOR_PERFORMANCE='y'))
    original = config.read_text()
    assert guard.check(root, config, opt, old)
    config.write_text(original + 'CONFIG_CC_OPTIMIZE_FOR_SIZE=y\n')
    assert not guard.check(root, config, opt, old)
    assert guard.check(root, config, manifest, old)
    config.write_text(config.read_text() + 'CONFIG_CC_OPTIMIZE_FOR_PERFORMANCE=y\n')
    assert guard.check(root, config, opt, old)
    config.write_text('CONFIG_CC_OPTIMIZE_FOR_SIZE=y\n')
    assert len(guard.check(root, config, opt, old)) == 2
    config.write_text(original)
    (root/'etc').mkdir()
    release = root/'etc/kernel-release'
    release.write_text('7.4.0\n')
    modules = dict(baseline, regular_files=['lib/modules/old/rtk_fc.ko'])
    stale = root/'lib/modules/old/rtk_fc.ko'
    stale.parent.mkdir(parents=True)
    stale.touch()
    assert guard.check(root, config, manifest, modules)
    current = root/'lib/modules/7.4.0/rtk_fc.ko'
    current.parent.mkdir()
    current.touch()
    assert not guard.check(root, config, manifest, modules)
    release.write_text('../old')
    assert guard.check(root, config, manifest, modules)
    program.chmod(0o644)
    assert any('required executable' in x for x in guard.check(root, config, manifest, baseline))
    program.unlink()
    assert len(guard.check(root, config, manifest, baseline)) == 2
    program.symlink_to('/bin/alias')
    assert len(guard.check(root, config, manifest, baseline)) == 2
    program.unlink()
    program.symlink_to('../../outside')
    assert len(guard.check(root, config, manifest, baseline)) == 2
print('PASS feature preservation: rooted symlinks, removals, execute bits, loops/escapes and Kconfig regressions')
