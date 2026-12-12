#!/usr/bin/env python3
"""Build the reviewed engine as a demand-mounted, read-only XPKG payload."""
import argparse, hashlib, os, subprocess, sys, tempfile
from pathlib import Path
base=Path(__file__).resolve().parents[1]
cli=argparse.ArgumentParser(description=__doc__)
cli.add_argument('output',type=Path)
args=cli.parse_args()
source=base/'build/AdGuardHome-mips'
with tempfile.TemporaryDirectory(dir=base/'build') as folder:
    work=Path(folder)
    d=work/'verify/usr/sbin'
    d.mkdir(parents=True)
    os.link(source,d/'AdGuardHome')
    subprocess.run([sys.executable,str(base/'tools/check-adguard.py'),str(work/'verify')],check=True)
    dest=work/'root/usr/local/share/adguard'
    dest.mkdir(parents=True)
    fs=dest/'engine.sqfs'
    env=dict(os.environ)
    env.pop('SOURCE_DATE_EPOCH',None)
    subprocess.run(['mksquashfs',str(d),str(fs),'-noappend','-all-root','-no-xattrs',
                    '-all-time','0','-mkfs-time','0','-comp','xz','-b','131072','-processors','2','-no-progress'],check=True,env=env,stdout=subprocess.DEVNULL)
    digest=hashlib.sha256(fs.read_bytes()).hexdigest()
    print('Engine volume',digest,fs.stat().st_size,flush=True)
    pin=base/'sdk/rootfs/usr/share/adguard/engine.sha256'
    if not pin.is_file() or pin.read_text().strip()!=digest:
        raise SystemExit('Review and pin the engine volume before signing')
    pkginfo=work/'PKGINFO'
    pkginfo.write_text('''pkgname = adguard-home
pkgver = 1.0.2
pkgdesc = AdGuard Home read-only engine image
arch = mips
isa = mips32
endian = big
float_abi = hard-float-fpxx
libc = glibc-2.41
loader = glibc-2.41-ld.so.1
os_abi_min = 1
os_abi_max = 1
''')
    if args.output.exists():raise SystemExit('Versioned package already exists')
    subprocess.run([sys.executable,str(base/'sdk/xpkg/package.py'),'--root',str(work/'root'),
                    '--metadata',str(pkginfo),'--output',str(args.output),'--key',
                    str(base/'sdk/secrets/rpk/package.pem'),'--key-id','package'],check=True)
