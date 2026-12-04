#!/usr/bin/env python3
"""Exercise the exact controller admission function for both layout profiles."""
from pathlib import Path
import subprocess,tempfile
BSP=Path(__file__).resolve().parents[2]
s=(BSP/'overlay/drivers/mtd/rtl9607c-spinand-ro.c').read_text()
f=s[s.index('static bool env_write_range('):s.index('static int sn_command(')]
with tempfile.TemporaryDirectory() as directory:
 p=Path(directory)
 for start,end in [(0x200000,0x8000000),(0x3500000,0x6800000)]:
  code='#include <stdbool.h>\n#include <stdint.h>\n#include <assert.h>\ntypedef int64_t loff_t; typedef uint64_t u64; typedef uint32_t u32;\n'+f'#define SYSTEM_START {start}ULL\n#define SYSTEM_END {end}ULL\n'+f+'''int main(void){
   for(uint64_t p=0;p<0x8000000;p+=131072)
    assert(env_write_range(p,131072,131072)==(p>=SYSTEM_START&&p+131072<=SYSTEM_END));
   assert(!env_write_range(-1,2048,2048));assert(!env_write_range(SYSTEM_START,0,2048));
   assert(!env_write_range(SYSTEM_START,2048,0));assert(!env_write_range(SYSTEM_END-2048,4096,2048));
   assert(!env_write_range(SYSTEM_START+1,2048,2048));assert(!env_write_range(SYSTEM_START,UINT64_MAX,2048));
   return 0;}'''
  (p/'test.c').write_text(code)
  subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Wno-sign-compare','-Werror',str(p/'test.c'),'-o',str(p/'test')],check=True)
  subprocess.run([str(p/'test')],check=True)
print('PASS: every eraseblock in both profiles; protected prefix, negative, overflow, zero and alignment rejection')
