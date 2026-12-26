#!/usr/bin/env python3
"""Check compatibility against the real target kernel's UBI argument parser."""
from pathlib import Path
import os
import subprocess,tempfile
b=Path(__file__).resolve().parents[1]
s=(Path(os.environ.get('BSP_TEST_KERNEL', b/'build/linux-7.4'))/'drivers/mtd/ubi/build.c').read_text()
struct=s[s.index('struct mtd_dev_param {'):s.index('/* Numbers of elements',s.index('struct mtd_dev_param {'))]
parser=s[s.index('static int ubi_mtd_param_parse('):s.index('module_param_call(mtd,')]
byteparser=s[s.index('static int bytes_str_to_int('):s.index('/**\n * ubi_mtd_param_parse')]
with tempfile.TemporaryDirectory() as t:
 p=Path(t);src=p/'test.c';exe=p/'test'
 src.write_text('''#define _GNU_SOURCE
#include <assert.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define MTD_PARAM_LEN_MAX 64
#define MTD_PARAM_MAX_COUNT 7
#define UBI_MAX_DEVICES 32
#define UBI_DEV_NUM_AUTO -1
#define pr_err(...) ((void)0)
#define pr_warn(...) ((void)0)
#define simple_strtoul strtoul
#define fallthrough __attribute__((fallthrough))
struct kernel_param {int unused;};
static int kstrtoint(const char *s,int base,int *out){char *end;errno=0;long n=strtol(s,&end,base);if(errno||end==s||*end||n<INT_MIN||n>INT_MAX)return -EINVAL;*out=(int)n;return 0;}
'''+struct+'''static int mtd_devs;
static struct mtd_dev_param mtd_dev_param[UBI_MAX_DEVICES];
'''+byteparser+parser+'\n#include "'+str(b/'overlay/arch/mips/rtl9607c/ubi-bootargs.h')+'"\n'+'''int main(void){char out[4096];
 assert(!ubi_mtd_param_parse("system",NULL));assert(mtd_dev_param[0].enable_fm==0);
 assert(rtl_ubi_bootargs("console=ttyS0 ubi.mtd=system ubi.fm_autoconvert=1",out,sizeof out)==1);
 assert(strstr(out,"ubi.mtd=system,0,0,-1,1"));
 assert(!ubi_mtd_param_parse("system,0,0,-1,1",NULL));assert(mtd_dev_param[1].enable_fm==1&&mtd_dev_param[1].ubi_num==-1);
 assert(rtl_ubi_bootargs("ubi.mtd=system,2048,20,0,0 ubi.fm_autoconvert=1",out,sizeof out)==0);
 assert(strstr(out,"system,2048,20,0,0"));
 assert(rtl_ubi_bootargs("ubi.mtd=system ubi.fm_autoconvert=0",out,sizeof out)==0);
 assert(rtl_ubi_bootargs("ubi.mtd=system ubi.fm_autoconvert=1 ubi.fm_autoconvert=0",out,sizeof out)==0);
 assert(rtl_ubi_bootargs("prefixubi.mtd=system ubi.fm_autoconvert=1",out,sizeof out)==0);
 assert(rtl_ubi_bootargs("ubi.mtd=system ubi.fm_autoconvert=1",out,16)<0);
 assert(rtl_ubi_bootargs("ubi.mtd=one ubi.mtd=two ubi.fm_autoconvert=Y",out,sizeof out)==2);
 assert(!ubi_mtd_param_parse("system,2048,20,0,0",NULL));assert(!mtd_dev_param[2].enable_fm);
 return 0;}
''')
 subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-Wno-unused-parameter','-fsanitize=address,undefined',str(src),'-o',str(exe)],check=True)
 subprocess.run([str(exe)],check=True)
print('PASS actual UBI parser: legacy disables Fastmap; normalization enables it; explicit disable, global policy, multi-device and bounds preserved')
