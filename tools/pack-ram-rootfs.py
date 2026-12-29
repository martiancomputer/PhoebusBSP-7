#!/usr/bin/env python3
"""Keep programs compressed in RAM; mutable configuration stays in initramfs.

Never reads or writes a flash device. The ordinary staging root is preserved.
"""
import argparse
import hashlib
import json
import lzma
from pathlib import Path
import shutil
import subprocess
import sys

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('source', type=Path)
parser.add_argument('output', type=Path)
parser.add_argument('rescue', type=Path)
parser.add_argument('--system-map', type=Path, help='static read-only system mapper')
parser.add_argument('--kernel-config', type=Path,
                    help='effective kernel .config; defaults to the adjacent linux-7.4 build')
args = parser.parse_args()
src, out = args.source.resolve(), args.output.resolve()
if src == out or out in src.parents or src in out.parents:
    raise SystemExit('Source and output must be separate directories')
if not (src/'init').is_file() or not args.rescue.is_file():
    raise SystemExit('Missing stage-two init or static rescue executable')
# A packed image must contain modules for its kernel, not an older staging build.
subprocess.run([sys.executable, str(Path(__file__).with_name('check-adguard.py')),str(src)],check=True)
release_file = src / 'etc/kernel-release'
if not release_file.is_file():
    raise SystemExit('Missing kernel release identity; rebuild/install target modules')
kernel_release = release_file.read_text().strip()
if not kernel_release or any(c not in 'abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._+-' for c in kernel_release):
    raise SystemExit('Invalid kernel release identity')
module_tree = src / 'lib/modules' / kernel_release
if not (module_tree / 'kernel/drivers/net/ethernet/realtek/rtk_fc.ko').is_file():
    raise SystemExit('Missing flow-cache module for target kernel')
for module in module_tree.rglob('*.ko'):
    if b'vermagic=' + kernel_release.encode() + b' ' not in module.read_bytes():
        raise SystemExit('Module release mismatch: ' + module.name)
# Preserve the last hardware-verified image's packaged feature surface.
# Incremental/manual callers may select a different build explicitly.
config = args.kernel_config or src.parent / 'linux-7.4/.config'
if not config.is_file():
    raise SystemExit('Missing effective kernel configuration; pass --kernel-config PATH after configuring the kernel')
subprocess.run([sys.executable, str(Path(__file__).resolve().parent /
                'check-feature-preservation.py'), '--rootfs', str(src),
                '--config', str(config)], check=True)
# A kernel-only iteration must never silently become a partial router image.
subprocess.run([sys.executable, str(Path(__file__).resolve().parents[1] /
                'sdk/rootfs/validate-rootfs.py'), str(src)], check=True)
# Every packaging path, including incremental builds, verifies logging first.
subprocess.run([sys.executable, str(Path(__file__).resolve().parents[1] /
                'sdk/rootfs/provision-telemetry.py'), '--check', str(src)], check=True)
# Reject stale, missing or corrupt firmware before replacing the prior staging tree.
subprocess.run([sys.executable, str(Path(__file__).resolve().parent /
                'build-bsp-firmware.py'), '--verify', '--vendor',
                str(Path(__file__).resolve().parents[1] / 'sdk/vendor/realtek-wireless'),
                '--output', str(src / 'lib/firmware')], check=True)
# Freeze defaults after all provisioning and validation, on every packaging path.
subprocess.run([sys.executable, str(Path(__file__).with_name('prepare-config-defaults.py')),
                str(src)], check=True)
if out.exists():
    # Only replace a staging directory created by this packager.
    if not (out/'.ram-rootfs-staging').is_file():
        raise SystemExit('Refusing to replace an unrelated directory')
    shutil.rmtree(out)
out.mkdir()
(out/'.ram-rootfs-staging').touch()
programs = out.parent/'system-files'
if programs.exists():
    if not (programs/'.program-staging').is_file():
        raise SystemExit('Refusing to replace unrelated program staging')
    shutil.rmtree(programs)
# The staging tree becomes the mounted /system root. Explicitly set the
# two public traversal paths even when a release is built with umask 077.
# Do not relax permissions on private provisioning data or the image file.
programs.mkdir()
programs.chmod(0o755)
(programs/'.program-staging').touch()
for entry in src.iterdir():
    if entry.name == 'lib':
        # Firmware is requested during kernel device initialization, before
        # PID 1 mounts /system. Keep it in the early archive; only programs
        # and shared libraries wait for the compressed filesystem.
        def library_ignore(path, names):
            if Path(path) == entry:
                return {'firmware'}
            if Path(path) == entry / 'modules':
                return set(names) - {kernel_release}
            return set()
        shutil.copytree(entry, programs/'lib', symlinks=True, ignore=library_ignore)
        (out/'lib').mkdir()
        (out/'lib').chmod(0o755)
        for child in entry.iterdir():
            if child.name == 'firmware':
                shutil.copytree(child, out/'lib/firmware', symlinks=True)
                # Keep the resident emergency firmware and both hardware cuts.
                # Linux first checks for raw files and then tries .xz.
                if 'CONFIG_FW_LOADER_COMPRESS_XZ=y' in config.read_text().splitlines():
                    for blob in (out/'lib/firmware/realtek').glob('rtl8192*/*.bin'):
                        if not blob.is_file() or blob.is_symlink():
                            raise SystemExit('Invalid early firmware file')
                        raw = blob.read_bytes()
                        data = lzma.compress(raw, format=lzma.FORMAT_XZ,
                            check=lzma.CHECK_CRC32, filters=[dict(
                                id=lzma.FILTER_LZMA2, dict_size=256*1024, preset=6)])
                        if lzma.decompress(data) != raw:
                            raise SystemExit('Early firmware round-trip failed')
                        compressed = blob.with_suffix('.bin.xz')
                        with compressed.open('xb') as output:
                            output.write(data)
                        shutil.copymode(blob, compressed)
                        blob.unlink()
            else:
                (out/'lib'/child.name).symlink_to('../system/lib/'+child.name)
    elif entry.name in ('bin','sbin','usr'):
        shutil.copytree(entry,programs/entry.name,symlinks=True)
        (out/entry.name).symlink_to('system/'+entry.name)
    elif entry.name == 'init':
        shutil.copy2(entry,out/'init-stage2')
    elif entry.is_symlink():
        (out/entry.name).symlink_to(entry.readlink())
    elif entry.is_dir():
        shutil.copytree(entry,out/entry.name,symlinks=True)
    else:
        shutil.copy2(entry,out/entry.name)
(out/'system').mkdir()
(out/'system').chmod(0o755)
(out/'rescue').mkdir()
shutil.copy2(args.rescue,out/'rescue/busybox')
(out/'rescue/busybox').chmod(0o755)
if args.system_map:
    for option in ('BLK_DEV_DM', 'MTD_UBI_BLOCK', 'MEMFD_CREATE', 'BLK_DEV_LOOP',
                   'RTL9607C_SINGLE_UBI_LAYOUT'):
        if f'CONFIG_{option}=y' not in config.read_text().splitlines():
            raise SystemExit(f'System mapper requires built-in {option}')
    shutil.copyfile(args.system_map, out/'rescue/system-map')
    (out/'rescue/system-map').chmod(0o700)
subprocess.run(['mksquashfs',str(programs),str(out/'system.sqfs'),'-noappend',
                '-comp','xz','-b','131072','-all-root','-no-xattrs',
                '-processors','2','-no-progress'],check=True)
init = '''#!/rescue/busybox sh
# Read-only compressed programs; all mutable state remains RAM-only.
BB=/rescue/busybox
rescue() {
    trap - EXIT
    # Keep PID 1 alive if the interactive shell exits. The non-interactive
    # parent waits for its child, which can acquire the serial controlling tty.
    while :; do
        PATH=/rescue:/bin:/sbin:/usr/bin:/usr/sbin $BB setsid -c $BB sh -i </dev/console >/dev/console 2>&1
        $BB sleep 1
    done
}
# A failed exec is fatal to noninteractive ash. Arm recovery first.
trap 'echo "init: stage-two handoff failed"; rescue' EXIT
$BB mount -t devtmpfs devtmpfs /dev 2>/dev/null
if [ -x /rescue/system-map ] && /rescue/system-map boot; then
    echo 'init: firmware program filesystem mounted read-only'
elif ! $BB mount -t squashfs -o loop,ro,nodev /system.sqfs /system; then
    echo 'init: compressed program mount failed; static rescue shell'
    rescue
else
    echo 'init: RAM program filesystem mounted read-only'
fi
[ -x /bin/sh ] && [ -s /init-stage2 ] && [ -r /init-stage2 ] || exit 1
exec /bin/sh /init-stage2
'''
(out/'init').write_text(init)
(out/'init').chmod(0o755)
logical=sum(p.stat().st_size for p in programs.rglob('*') if p.is_file() and not p.is_symlink())
packed=(out/'system.sqfs').stat().st_size+sum(p.stat().st_size for p in (out/'rescue').iterdir())
early_firmware=sum(p.stat().st_size for p in (out/'lib/firmware').rglob('*') if p.is_file() and not p.is_symlink())
record={'program_bytes_uncompressed':logical,'early_firmware_bytes':early_firmware,'program_bytes_compressed_and_rescue':packed,
        'storage_reduction_bytes':logical-packed,
        'squashfs_sha256':hashlib.sha256((out/'system.sqfs').read_bytes()).hexdigest(),
        'runtime_ram_target_verified':False}
(out.parent/'ram-rootfs-manifest.json').write_text(json.dumps(record,indent=2)+'\n')
print(json.dumps(record,indent=2))
