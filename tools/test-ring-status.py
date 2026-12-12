#!/usr/bin/env python3
"""Exercise compiled ring status callbacks with synthetic descriptor arrays only."""
from pathlib import Path
import tempfile, subprocess
root=Path(__file__).resolve().parents[1]
def function(s,name):
    start=s.index(name)
    return s[start:s.index('\n}',start)+2]
for tree in ['overlay/drivers/net/ethernet/realtek','sdk/vendor/realtek-net']:
    s=(root/tree/'rtl86900/nicDriver/re8686_rtl9607c.c').read_text(encoding='latin1')
    c=r'''
#include <assert.h>
#include <stdint.h>
#define MAX_TXRING_NUM 5
#define MAX_RXRING_NUM 6
#define TxCDO1 100
#define RxCDO 200
#define RxCDO2 300
#define ADDR_OFFSET 8
#define DescOwn 1
#define KERN_INFO ""
#define printk(...) ((void)0)
#define seq_printf(...) ((void)0)
#define file_inode(x) (x)
#define pde_data(x) ((x)->p)
#define PDE_DATA(x) pde_data(x)
typedef uint16_t u16;
struct desc{unsigned addr,opts1;};
struct packet{void *skb;};
struct re_private {
 int gmac,tx_ring_show_bitmap,rx_ring_show_bitmap;
 int re8670_tx_ring_size[5],re8670_rx_ring_size[6],tx_Mhqtail[5],tx_Mhqhead[5],rx_Mtail[6];
 struct desc *tx_Mhqring[5], *rx_Mring[6];
 struct packet *tx_skb[5], *rx_skb[6];
};
struct file {struct re_private *p;};
struct seq_file {struct file *private;};
static int expected,calls;
static u16 RLE0787_R16(int gmac,int offset){assert(gmac==1&&offset==expected);calls++;return 42;}
'''
    for name in ('static inline int idx_sw2hw(','static inline int idx_hw2sw(','static int tx_ring_read(','static int rx_ring_read('):
        c+=function(s,name)+'\n'
    c+='''
int main(void){
 struct re_private cp={.gmac=1};struct file f={&cp};struct seq_file m={&f};
 struct desc desc[1024];struct packet skb[1024];
 for(int j=0;j<5;j++){
  cp.tx_ring_show_bitmap=1<<j;cp.re8670_tx_ring_size[j]=1024;
  cp.tx_Mhqring[j]=desc;cp.tx_skb[j]=skb;
  expected=100+8*(4-j);calls=0;assert(!tx_ring_read(&m,0)&&calls==1);
 }
 for(int j=0;j<6;j++){
  cp.rx_ring_show_bitmap=1<<j;cp.re8670_rx_ring_size[j]=1024;
  cp.rx_Mring[j]=desc;cp.rx_skb[j]=skb;
  expected=j?300+8*(j-1):200;calls=0;assert(!rx_ring_read(&m,0)&&calls==1);
 }
}
'''
    with tempfile.TemporaryDirectory() as tmp:
        binary=Path(tmp)/'test'
        subprocess.run(['cc','-x','c','-fsanitize=undefined,address','-o',binary,'-'],input=c,text=True,check=True)
        subprocess.run([binary],check=True)
print('PASS one register observation per enabled ring across five TX and six RX rings in both trees')
