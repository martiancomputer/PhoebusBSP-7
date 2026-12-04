#!/usr/bin/env python3
"""Seal all migration inputs before the operator starts any NAND operation."""
from pathlib import Path
import argparse,hashlib,json,os,shutil,subprocess,sys
BSP=Path(__file__).resolve().parents[2]
try:from cryptography.hazmat.primitives import serialization
except ImportError:
 candidates=list((BSP/'build/host-tools/python/usr/lib').glob(f'python{sys.version_info.major}.{sys.version_info.minor}/site-packages'))
 if candidates:sys.path.insert(0,str(candidates[0]))
 from cryptography.hazmat.primitives import serialization
work = BSP / 'build/nand-layout'
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--config', type=Path, required=True)
parser.add_argument('--manifest', type=Path, default=work / 'image-manifest.json',
                    help='manifest for the kernel paired with the installed U-Boot')
a = parser.parse_args()
record = json.loads(a.manifest.read_text())
subprocess.run([str(work/'system-layout-check-host'),'--config-only',str(a.config.resolve())],check=True)
if not 0<a.config.stat().st_size<=8*1024*1024:raise SystemExit('configuration export outside bounded size')
ready=work/'ready';ready.mkdir(mode=0o700,exist_ok=True);ready.chmod(0o700)
expected={'kernel.img','system.ubi','config.tar','authorization','authorization.sig','layout','layout.sig','SHA256SUMS'}
if any(p.name not in expected for p in ready.iterdir()):raise SystemExit('unexpected files in ready directory; inspect before preparing again')
sources={'kernel.img':BSP/'images'/record['kernel'],'system.ubi':BSP/'images'/record['ubi'],'config.tar':a.config.resolve()}
for name,source in sources.items():
 dest=ready/(name+'.part');shutil.copyfile(source,dest);dest.chmod(0o600);os.replace(dest,ready/name)
assert hashlib.sha256((ready/'kernel.img').read_bytes()).hexdigest()==record['kernel_sha256']
assert hashlib.sha256((ready/'system.ubi').read_bytes()).hexdigest()==record['ubi_sha256']
keys=BSP/'sdk/secrets/rpk'
root=serialization.load_pem_private_key((keys/'root.pem').read_bytes(),None)
firmware=serialization.load_pem_private_key((keys/'firmware.pem').read_bytes(),None)
pub=lambda key:key.public_key().public_bytes(serialization.Encoding.Raw,serialization.PublicFormat.Raw).hex()
assert (BSP/'build/rootfs-tree/etc/rpk/root.pub').read_text()==pub(root)+'\n'
auth=(BSP/'build/rootfs-tree/etc/rpk/authorization').read_text().splitlines()
existing=[line for line in auth if line.startswith('key firmware ')]
if existing:
 assert existing==['key firmware firmware '+pub(firmware)+' active']
else:
 auth[1]='sequence '+str(int(auth[1].split()[1])+1)
 auth.append('key firmware firmware '+pub(firmware)+' active')
body=('\n'.join(auth)+'\n').encode();(ready/'authorization').write_bytes(body)
(ready/'authorization.sig').write_text('RPK-SIG-1 root '+root.sign(b'RPK-AUTH-v1\n'+body).hex()+'\n')
device=(BSP/'build/rootfs-tree/etc/rpk/device').read_text().strip()
layout='XPKG-SYSTEM-LAYOUT-1\nboard rtl9607cv2\ndevice '+device+'\noffset 2097152\nsize 132120576\n'
for label,name in [('kernel','kernel.img'),('ubi','system.ubi'),('config','config.tar')]:
 data=(ready/name).read_bytes();layout+=f'{label} {hashlib.sha256(data).hexdigest()} {len(data)}\n'
body=layout.encode();(ready/'layout').write_bytes(body)
(ready/'layout.sig').write_text('RPK-SIG-1 firmware '+firmware.sign(b'XPKG-LAYOUT-v1\n'+body).hex()+'\n')
for path in ready.iterdir():
 if path.is_file():path.chmod(0o600)
subprocess.run([str(work/'system-layout-check-host'),str(ready),device,str(BSP/'build/rootfs-tree/etc/rpk/root.pub')],check=True)
(ready/'SHA256SUMS').write_text(''.join(hashlib.sha256(p.read_bytes()).hexdigest()+'  '+p.name+'\n' for p in sorted(ready.iterdir()) if p.name!='SHA256SUMS'))
print('READY: all migration payloads and signatures verified. No device operation was performed.')
