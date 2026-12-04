#!/usr/bin/env python3
"""File-only signed receipt and archive admission tests; no MTD operations."""
from pathlib import Path
import hashlib,io,os,struct,subprocess,sys,tarfile,tempfile,zlib
BSP=Path(__file__).resolve().parents[2]
try:from cryptography.hazmat.primitives import serialization
except ImportError:
 for p in (BSP/'build/host-tools/python/usr/lib').glob(f'python{sys.version_info.major}.{sys.version_info.minor}/site-packages'):sys.path.insert(0,str(p))
 from cryptography.hazmat.primitives import serialization
from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PrivateKey
checker=BSP/'build/nand-layout/system-layout-check-host'
with tempfile.TemporaryDirectory() as temporary:
 root=Path(temporary);key=Ed25519PrivateKey.generate();fw=Ed25519PrivateKey.generate()
 pub=lambda k:k.public_key().public_bytes(serialization.Encoding.Raw,serialization.PublicFormat.Raw).hex()
 (root/'root.pub').write_text(pub(key)+'\n')
 auth=('RPK-AUTH-1\nsequence 1\nexpires 4102444800\nkey firmware firmware '+pub(fw)+' active\n').encode()
 (root/'authorization').write_bytes(auth);(root/'authorization.sig').write_text('RPK-SIG-1 root '+key.sign(b'RPK-AUTH-v1\n'+auth).hex()+'\n')
 payload=b'fixture-only';header=bytearray(struct.pack('>7I4B32s',0x27051956,0,0,len(payload),0x80001000,0x81000000,zlib.crc32(payload),5,5,2,1,b'fixture'))
 header[4:8]=struct.pack('>I',zlib.crc32(header));(root/'kernel.img').write_bytes(header+payload)
 (root/'system.ubi').write_bytes(bytes(131072))
 def archive(name='config/confirmed.bin',kind=tarfile.REGTYPE,target=''):
  with tarfile.open(root/'config.tar','w',format=tarfile.USTAR_FORMAT) as tar:
   item=tarfile.TarInfo(name);item.type=kind;item.mode=0o600;item.uid=item.gid=0;item.linkname=target
   item.size=7 if kind==tarfile.REGTYPE else 0
   tar.addfile(item,io.BytesIO(b'fixture') if item.size else None)
 def seal(offset=2097152):
  text=f'XPKG-SYSTEM-LAYOUT-1\nboard rtl9607cv2\ndevice '+('0'*64)+f'\noffset {offset}\nsize 132120576\n'
  for label,name in [('kernel','kernel.img'),('ubi','system.ubi'),('config','config.tar')]:
   data=(root/name).read_bytes();text+=f'{label} {hashlib.sha256(data).hexdigest()} {len(data)}\n'
  data=text.encode();(root/'layout').write_bytes(data);(root/'layout.sig').write_text('RPK-SIG-1 firmware '+fw.sign(b'XPKG-LAYOUT-v1\n'+data).hex()+'\n')
 def run(good=True,device='0'*64):
  r=subprocess.run([str(checker),str(root),device,str(root/'root.pub')],capture_output=True,text=True)
  assert (r.returncode==0)==good,r.stdout+r.stderr
 archive();seal();run();run(False,'1'*64)
 seal(0);run(False)
 for name,kind,target in [('../escape',tarfile.REGTYPE,''),('/dev/mtd0',tarfile.REGTYPE,''),('config/shadow',tarfile.SYMTYPE,'/etc/shadow'),('config/device',tarfile.CHRTYPE,''),('config/hard',tarfile.LNKTYPE,'config/confirmed.bin')]:
  archive(name,kind,target);seal();run(False)
 archive();seal();(root/'kernel.img').write_bytes(b'changed');run(False)
print('PASS: signed receipt, device and offset binding, payload tamper and unsafe archive rejection')
