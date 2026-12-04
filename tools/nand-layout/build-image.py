#!/usr/bin/env python3
"""Build and validate a single-system UBI image. Opens host files only."""
from pathlib import Path
import argparse,hashlib,json,struct,subprocess,zlib
BSP=Path(__file__).resolve().parents[2]
p=argparse.ArgumentParser(description=__doc__)
p.add_argument('--kernel',type=Path,default=BSP/'images/uImage-7.4-rc5-1.7-single-ubi-xpkg')
a=p.parse_args();kernel=a.kernel.resolve();work=BSP/'build/nand-layout';work.mkdir(parents=True,exist_ok=True)
if not kernel.is_file() or not 64<kernel.stat().st_size<=48*1024*1024:raise SystemExit('missing or oversized kernel')
release=(BSP/'build/rootfs-tree/etc/kernel-release').read_text().strip()
subprocess.run(['python3',str(BSP/'tools/check-kernel-image.py'),str(kernel),'--release',release],check=True)
config=subprocess.check_output([str(BSP/'build/linux-7.4-rc5/scripts/extract-ikconfig'),str(kernel)],text=True)
if 'CONFIG_RTL9607C_SINGLE_UBI_LAYOUT=y' not in config.splitlines():raise SystemExit('kernel is not the single-layout profile')
name=kernel.name.replace('uImage-','system-',1)+'.ubi';output=BSP/'images'/name
if output.exists():raise SystemExit('versioned UBI image already exists; preserve it and choose a new revision')
empty=work/'empty-root';empty.mkdir(exist_ok=True);empty.chmod(0o755)
if any(empty.iterdir()):raise SystemExit('expected empty filesystem source')
rootimage=work/'rootdata.ubifs'
subprocess.run([str(BSP/'build/mtd-tools/host/mkfs.ubifs'),'-r',str(empty),'-m','2048','-e','126976','-c','562','-x','zlib','-F','-U','-o',str(rootimage)],check=True)
ini=work/'ubinize.ini';ini.write_text(f'[kernel]\nmode=ubi\nimage={kernel}\nvol_id=0\nvol_type=static\nvol_name=kernel\nvol_size=48MiB\n\n[rootdata]\nmode=ubi\nimage={rootimage}\nvol_id=1\nvol_type=dynamic\nvol_name=rootdata\nvol_size=68MiB\n')
digest=hashlib.sha256(kernel.read_bytes()).hexdigest();temporary=output.with_name(output.name+'.next')
subprocess.run([str(BSP/'build/mtd-tools/host/ubinize'),'-o',str(temporary),'-p','131072','-m','2048','-s','2048','-O','2048','-Q',str(int(digest[:8],16)),str(ini)],check=True)
# Validate every EC/VID header, both volume tables and reconstructed kernel data.
image=temporary.read_bytes();assert len(image)%131072==0
crc=lambda b:zlib.crc32(b)^0xffffffff
be=lambda b:struct.unpack('>I',b)[0]
blocks={};tables=0
for offset in range(0,len(image),131072):
 block=image[offset:offset+131072];ec=block[:64];vid=block[2048:2112]
 assert ec[:4]==b'UBI#' and be(ec[60:64])==crc(ec[:60])
 assert be(ec[16:20])==2048 and be(ec[20:24])==4096
 assert vid[:4]==b'UBI!' and be(vid[60:64])==crc(vid[:60])
 volume,logical=be(vid[8:12]),be(vid[12:16])
 if volume==0x7fffefff:
  tables+=1
  for number,expected in enumerate([(397,2,b'kernel'),(562,1,b'rootdata')]):
   record=block[4096+172*number:4096+172*(number+1)]
   assert be(record[168:172])==crc(record[:168])
   n=struct.unpack('>H',record[14:16])[0]
   assert (be(record[:4]),record[12],record[16:16+n])==expected
 elif volume==0:
  assert vid[5]==2 and logical not in blocks
  data=block[4096:4096+be(vid[20:24])]
  assert be(vid[32:36])==crc(data)
  blocks[logical]=data
 else:assert volume==1
assert tables==2 and sorted(blocks)==list(range(len(blocks)))
assert hashlib.sha256(b''.join(blocks[i] for i in sorted(blocks))).hexdigest()==digest
temporary.rename(output)
record=dict(kernel=kernel.name,kernel_sha256=digest,kernel_bytes=kernel.stat().st_size,
 ubi=output.name,ubi_sha256=hashlib.sha256(image).hexdigest(),ubi_bytes=len(image),
 partition_offset=0x200000,partition_bytes=0x7e00000,peb_bytes=131072,min_io_bytes=2048,
 leb_bytes=126976,kernel_reserved_lebs=397,rootdata_reserved_lebs=562,hardware_tested=False)
(work/'image-manifest.json').write_text(json.dumps(record,indent=2)+'\n')
print(json.dumps(record,indent=2))
