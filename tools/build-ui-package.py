#!/usr/bin/env python3
"""Package all six UI assets for authenticated XPKG updates; no router changes."""
from pathlib import Path
import argparse,os,shutil,subprocess,sys
BSP=Path(__file__).resolve().parents[1]
try:import cryptography
except ImportError:
 paths=list((BSP/'build/host-tools/python/usr/lib').glob(f'python{sys.version_info.major}.{sys.version_info.minor}/site-packages'))
 if paths:sys.path.insert(0,str(paths[0]))
 import cryptography
p=argparse.ArgumentParser(description=__doc__);p.add_argument('--assets',type=Path,default=BSP/'sdk/management/ui');p.add_argument('--version',default='1.0');a=p.parse_args()
if not a.version or any(c not in '0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz._+-' for c in a.version):raise SystemExit('invalid package version')
work=BSP/'build/ui-update'/a.version;payload=work/'root/usr/local/share/router-mgmt';payload.mkdir(parents=True,exist_ok=True)
names=('index.html','app.js','monitor.js','admin.js','style.css','login.css')
for name in names:
 source=a.assets/name
 if source.is_symlink() or not source.is_file() or not 0<source.stat().st_size<=300*1024:raise SystemExit('invalid asset: '+name)
 shutil.copyfile(source,payload/name);(payload/name).chmod(0o644)
size=sum((payload/name).stat().st_size for name in names)
meta=work/'PKGINFO';meta.write_text('pkgname = router-ui\npkgver = '+a.version+'\npkgdesc = Complete authenticated router UI assets\narch = mips\nisa = mips32\nendian = big\nfloat_abi = hard-float-fpxx\nlibc = glibc-2.41\nloader = glibc-2.41-ld.so.1\nos_abi_min = 1\nos_abi_max = 1\ninstalled_bytes = '+str(size)+'\nfile_count = 6\n')
output=BSP/'images'/('router-ui-'+a.version+'.pkg.tar.zst')
if output.exists():raise SystemExit('versioned package exists; increment --version')
env=dict(os.environ,PYTHONPATH=os.pathsep.join(sys.path))
subprocess.run([sys.executable,str(BSP/'sdk/xpkg/package.py'),'--root',str(work/'root'),'--metadata',str(meta),'--output',str(output),'--key',str(BSP/'sdk/secrets/rpk/package.pem'),'--key-id','package'],env=env,check=True)
print('UI package built. Kernel and authentication backend are unchanged.')
