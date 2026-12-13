#!/usr/bin/env python3
"""Run the RTL9607C LAN link decoder against a stub switch, without hardware."""
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
driver = (root / 'overlay/drivers/net/ethernet/realtek/rtl86900/nicDriver/re8686_rtl9607c.c').read_text()
start = driver.index('static int rtl_ethtool_get_link_ksettings(')
decoder = driver[start:driver.index('\n}', start) + 2]
assert '.get_link_ksettings\t= rtl_ethtool_get_link_ksettings' in driver
fixture = r"""
#include <assert.h>
#include <errno.h>
#include <linux/ethtool.h>
typedef unsigned u32;
struct net_device { u32 txPortMask; };
struct ethtool_link_ksettings { struct ethtool_link_settings base; };
#define DEVPRIV(dev) (dev)
#define READ_ONCE(v) (v)
#define BIT(n) (1U << (n))
#define __ffs(x) __builtin_ctz(x)
#define is_power_of_2(v) ((v) && !((v) & ((v)-1)))
enum { RT_ERR_OK=0, PORT_LINKUP=1 };
typedef enum { PORT_SPEED_10M, PORT_SPEED_100M, PORT_SPEED_1000M, OTHER } rtk_port_speed_t;
typedef enum { PORT_HALF_DUPLEX, PORT_FULL_DUPLEX } rtk_port_duplex_t;
typedef int rtk_port_linkStatus_t;
static unsigned expected, calls;
static int link, error;
static rtk_port_speed_t speed;
static rtk_port_duplex_t duplex;
static int rtk_port_link_get(unsigned p, int *up){
 assert(p==expected); *up=link;return error==1;
}
static int rtk_port_speedDuplex_get(unsigned p,rtk_port_speed_t *s,rtk_port_duplex_t *d){
 assert(p==expected);calls++;*s=speed;*d=duplex;return error==2;
}
""" + decoder + r"""
int main(void){
 struct net_device dev={0};
 struct ethtool_link_ksettings cmd={0};
 int rates[]={10,100,1000};
 for(expected=0;expected<4;expected++){
  dev.txPortMask=BIT(expected); link=1;error=0;
  for(int i=0;i<3;i++)for(int j=0;j<2;j++){
   speed=i;duplex=j;
   assert(!rtl_ethtool_get_link_ksettings(&dev,&cmd));
   assert(cmd.base.speed==(unsigned)rates[i] && cmd.base.duplex==j);
  }
  unsigned n=calls; link=0;
  assert(!rtl_ethtool_get_link_ksettings(&dev,&cmd) && calls==n);
  assert(cmd.base.speed==(unsigned)SPEED_UNKNOWN && cmd.base.duplex==DUPLEX_UNKNOWN);
  link=1;speed=OTHER;
  assert(rtl_ethtool_get_link_ksettings(&dev,&cmd)==-EOPNOTSUPP);
  for(error=1;error<=2;error++)assert(rtl_ethtool_get_link_ksettings(&dev,&cmd)==-EIO);
 }
 unsigned bad[]={0,3,BIT(5),BIT(6),BIT(9)};
 for(unsigned i=0;i<5;i++){
  dev.txPortMask=bad[i];
  assert(rtl_ethtool_get_link_ksettings(&dev,&cmd)==-EOPNOTSUPP);
 }
}
"""
with tempfile.TemporaryDirectory() as tmp:
    exe = str(Path(tmp) / 'lan-link')
    subprocess.run(['cc', '-std=c11', '-Wall', '-Werror', '-x', 'c', '-', '-o', exe],
                   check=True, input=fixture, text=True)
    subprocess.run([exe], check=True)
print('PASS LAN 1–4, 10/100/1000, both duplex modes, link down, read errors and non-LAN masks')
