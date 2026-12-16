#!/usr/bin/env python3
"""Test production auxiliary status decoding with fake registers and sysfs."""
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
hw = (root / 'overlay/arch/mips/rtl9607c/hwmon.c').read_text()
server = (root / 'sdk/management/server.c').read_text()
clock = hw[hw.index('static ssize_t rlx5281_clock_khz_show'):hw.index('static DEVICE_ATTR_RO(rlx5281_clock_khz)')]
reader = server[server.index('static long rlx_read('):server.index('static void sample_read(')]
stub = r"""
#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
struct device;
struct device_attribute;
typedef uint32_t u32;
#define __iomem
#define BIT(n) (1u<<(n))
#define sysfs_emit(buf,...) snprintf(buf,32,__VA_ARGS__)
static u32 enabled,pll,selector,cmu;
static u32 __raw_readl(void *p) {
    switch((uintptr_t)p){
      case 0xb8000044: return enabled;
      case 0xb8000204: return pll;
      case 0xb8000200: return selector;
      case 0xb8000390: return cmu;
      default: abort();
    }
}
static const char *usage;
static int read_small(const char *p,char *buf,size_t len) {
    if(!strcmp(p,"/sys/class/hwmon/hwmon2/rlx5281_clock_khz"))
        return rlx5281_clock_khz_show(NULL,NULL,buf);
    assert(!strcmp(p,"/sys/class/hwmon/hwmon2/rlx5281_usage_permille"));
    return usage ? snprintf(buf,len,"%s",usage) : -1;
}
"""
tests = r"""
int main(void) {
    selector=0x80101e00;
    assert(rlx_read(2,"clock_khz",1625000)==0);
    enabled=BIT(5);
    assert(rlx_read(2,"clock_khz",1625000)==-1);
    pll=BIT(5);
    cmu=0x80000070;
    assert(rlx_read(2,"clock_khz",1625000)==800000);
    selector=0x801e1e00;
    assert(rlx_read(2,"clock_khz",1625000)==800000);
    cmu=0x11;
    assert(rlx_read(2,"clock_khz",1625000)==400000);
    assert(rlx_read(2,"usage_permille",1000)==-1);
    usage="0\n";assert(rlx_read(2,"usage_permille",1000)==0);
    usage="186\n";assert(rlx_read(2,"usage_permille",1000)==186);
    usage="1000\n";assert(rlx_read(2,"usage_permille",1000)==1000);
    usage="1001\n";assert(rlx_read(2,"usage_permille",1000)==-1);
    usage="5%";assert(rlx_read(2,"usage_permille",1000)==-1);
    usage="-1";assert(rlx_read(2,"usage_permille",1000)==-1);
    return 0;
}
"""
split = stub.index('static const char *usage;')
with tempfile.TemporaryDirectory() as work:
    src = Path(work)/'check.c'
    exe = Path(work)/'check'
    src.write_text(stub[:split]+clock+stub[split:]+reader+tests)
    subprocess.run(['cc','-Wall','-Werror','-fsanitize=undefined,address',src,'-o',exe],check=True)
    subprocess.run([exe],check=True)
print('PASS RLX5281 disabled state, gated PLL, CPU0 independence, CMU and optional utilization')
