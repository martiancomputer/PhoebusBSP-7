#!/usr/bin/env python3
"""Compile the actual U-Boot argument filter and exercise storage-layout isolation."""
from pathlib import Path
import argparse,subprocess,tempfile
p=argparse.ArgumentParser();p.add_argument('--uboot',type=Path,default=Path.home()/'u-boot');a=p.parse_args()
s=(a.uboot/'board/realtek/phoebus/stock-boot.c').read_text()
function=s[s.index('static int single_bootargs('):s.index('static int stock_load(')]
with tempfile.TemporaryDirectory() as temp:
 source=Path(temp)/'test.c';binary=Path(temp)/'test'
 source.write_text('#define _GNU_SOURCE\n#include <stdbool.h>\n#include <stdio.h>\n#include <stdlib.h>\n#include <string.h>\n#include <assert.h>\n'+function+'''int main(void){char out[256];
 assert(!single_bootargs("console=ttyS0,115200 ubi.mtd=ubi_device_1 root=31:9 mtdparts=legacy rdinit=old ethaddr=board-mac wan=eth0.8 hwnat=1",out,sizeof(out)));
 assert(!strcmp(out,"console=ttyS0,115200 ethaddr=board-mac wan=eth0.8 hwnat=1"));
 assert(single_bootargs("too-long",out,2));
 assert(!single_bootargs("ubi.mtd=one ubi.mtd=two maintenance=1",out,sizeof(out))&&!*out);
 return 0;}''')
 subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror',str(source),'-o',str(binary)],check=True)
 subprocess.run([str(binary)],check=True)
print('PASS: legacy root/UBI arguments removed; console/network identity retained; bounds checked')
