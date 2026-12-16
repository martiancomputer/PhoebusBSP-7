#!/usr/bin/env python3
"""Exercise the Linux NAND reader with distinct cached/physical DMA memory.

The real read/BCH code is compiled under ASan/UBSan. Register and DMA API mocks
check ownership and output across parallel transfers and failure paths.
"""
from pathlib import Path
import subprocess
import tempfile
import argparse

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--baseline', type=Path, help='require unchanged programming layer and partition policy')
args = parser.parse_args()
root = Path(__file__).resolve().parents[1]
source = (root / 'overlay/drivers/mtd/rtl9607c-spinand-ro.c').read_text()
def region(begin, end):
    a = source.index(begin)
    return source[a:source.index(end, a)]

prefix = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <stdlib.h>
typedef uint8_t u8;typedef uint32_t u32;typedef uint64_t u64;
typedef uintptr_t dma_addr_t;typedef long long loff_t;
#define __iomem
#define __aligned(n) __attribute__((aligned(n)))
#define SZ_128M (128U*1024*1024)
#define SZ_256M (256U*1024*1024)
#define ARRAY_SIZE(a) (sizeof(a)/sizeof((a)[0]))
#define BIT(n) (1U<<(n))
#define GENMASK(h,l) (((~0U)<<(l))&((~0U)>>(31-(h))))
#define IS_ALIGNED(v,a) (!((v)&((a)-1)))
#define DMA_BIDIRECTIONAL 0
#define NSEC_PER_MSEC 1000000ULL
#define MTD_OPS_RAW 0
#define MTD_OPS_PLACE_OOB 1
#define MTD_OPS_AUTO_OOB 2
#define min(a,b) ((a)<(b)?(a):(b))
#define max(a,b) ((a)>(b)?(a):(b))
#define min_t(t,a,b) min((t)(a),(t)(b))
#define max_t(t,a,b) max((t)(a),(t)(b))
#define swap(a,b) do {__typeof__(a) t=(a);(a)=(b);(b)=t;}while(0)
#define hweight32(x) __builtin_popcount((u32)(x))
#define dma_wmb() ((void)0)
#define dma_rmb() ((void)0)
#define dev_err_ratelimited(...) ((void)0)
#define dev_warn_ratelimited(...) ((void)0)
struct device {int unused;};struct mutex {int locked;};
struct mtd_info {void *priv;struct {unsigned corrected,failed;} ecc_stats;};
struct mtd_oob_ops {int mode;size_t len,ooblen,ooboffs,retlen,oobretlen;u8 *datbuf,*oobbuf;};
static void mutex_lock(struct mutex *m){assert(!m->locked);m->locked=1;}
static void mutex_unlock(struct mutex *m){assert(m->locked);m->locked=0;}
static u32 unaligned(const u32 *p){u32 v;memcpy(&v,p,4);return v;}
#define get_unaligned(p) unaligned(p)
'''
model = r'''
static struct phoebus_nand *active;
static u8 coherent[4096] __aligned(32),cpu[2][4096] __aligned(32),physical[2][4096] __aligned(32);
static unsigned page_for_buf[3],cs,column,last_op,feature,dma_address,dma_len,ecc_address,ecc_tag,ecc_status;
static unsigned nand_pending,nand_polls,overlaps,device_syncs,cpu_syncs,commands,schedules;
static bool nand_timeout,bch_timeout,array_timeout,controller_timeout,uncorrectable;
static unsigned correction,freed;
static u64 ticks;
static unsigned delay_page, busy_samples;
static bool stuck_cs;
static u32 array_status(void){
 if(feature!=0xc0)return 0;
 if(column==delay_page && busy_samples){
  busy_samples--;
  ticks+=27*NSEC_PER_MSEC;
  return 1U<<24;
 }
 return array_timeout?1U<<24:0;
}
static u8 flash(unsigned page,unsigned col){if(page==7 || (col>=2048&&col<2050))return 255;return (page*19+col*13+37)%251;}
static unsigned find(dma_addr_t dma,unsigned *off){
 if(dma>=0x100000&&dma<0x101000){*off=dma-0x100000;return 0;}
 if(dma>=0x200000&&dma<0x201000){*off=dma-0x200000;return 1;}
 if(dma>=0x300000&&dma<0x301000){*off=dma-0x300000;return 2;}
 assert(!"DMA outside private buffers");return 0;}
static u8 *mem(unsigned which,bool cached){return which?(cached?cpu[which-1]:physical[which-1]):coherent;}
static void valid_sync(unsigned off,size_t bytes){assert((off==0&&bytes==4096)||(off%512==0&&off<2048&&bytes==512)||(off==2176&&bytes==32));}
static void dma_sync_single_for_device(struct device *dev,dma_addr_t dma,size_t bytes,int dir){(void)dev;assert(dir==DMA_BIDIRECTIONAL);unsigned off,id=find(dma,&off);assert(id);valid_sync(off,bytes);memcpy(mem(id,false)+off,mem(id,true)+off,bytes);device_syncs++;}
static void dma_sync_single_for_cpu(struct device *dev,dma_addr_t dma,size_t bytes,int dir){(void)dev;assert(dir==DMA_BIDIRECTIONAL);unsigned off,id=find(dma,&off);assert(id);valid_sync(off,bytes);memcpy(mem(id,true)+off,mem(id,false)+off,bytes);cpu_syncs++;}
static void finish_nand(void){unsigned off,id=find(dma_address,&off);assert(!off);for(unsigned i=0;i<2112;i++)mem(id,false)[i]=flash(column,i);page_for_buf[id]=column;nand_pending=0;}
static u32 rd(void *base,unsigned reg){
 if(base==(void*)1){
  if(reg==SN_STATUS){if(nand_pending&&!nand_timeout&&nand_polls++>0)finish_nand();return cs|(nand_pending?SN_DMA_BUSY:0)|(controller_timeout?BIT(3):0);}
  if(reg==SN_RDATA){if(last_op==0x0f)return array_status();u32 v=0;for(unsigned i=0;i<4;i++)v|=(u32)flash(column,feature+i)<<(24-8*i);return v;}
 }else{assert(base==(void*)2);if(reg==ECC_STATUS)return bch_timeout?3:ecc_status;if(reg==ECC_CFG)return 0x00101003;}
 return 0;}
static void wr(void *base,unsigned reg,u32 value){
 if(base==(void*)1){
  if(reg==SN_CS){assert(!nand_pending);if(!stuck_cs)cs=value;return;}
  if(reg==SN_WDATA){assert(cs==0&&!nand_pending);last_op=value>>24;commands++;assert(last_op==0x13||last_op==0x0f||last_op==0x03||last_op==0x3b||last_op==0x6b);if(last_op==0x13)column=value&0xffffff;else if(last_op==0x0f)feature=(value>>16)&255;else feature=(value>>8)&0xffff;return;}
  if(reg==SN_DMA_ADDR){dma_address=value;return;}
  if(reg==SN_DMA_LEN){dma_len=value;return;}
  if(reg==SN_DMA_TRIG){assert(value==0&&cs==0&&!nand_pending);assert((dma_len&0xfffff)==2112);unsigned off,id=find(dma_address,&off);assert(!off);if(id)assert(active->read_buf[id-1].owner==NAND_BUF_NAND);nand_pending=1;nand_polls=0;return;}
 }else{
  assert(base==(void*)2);
  if(reg==ECC_DATA)ecc_address=value;
  if(reg==ECC_TAG)ecc_tag=value;
  if(reg==ECC_TRIG){
   assert(value==0);unsigned off,id=find(ecc_address,&off),to,tagid=find(ecc_tag,&to);assert(off<2048&&off%512==0&&id==tagid&&to==2176);
   if(id)assert(active->read_buf[id-1].owner==NAND_BUF_BCH);
   if(nand_pending){unsigned no,nid=find(dma_address,&no);assert(nid!=id);overlaps++;}
   unsigned sector=off/512,page=page_for_buf[id];ecc_status=uncorrectable?BIT(8):correction<<12;
   if(!bch_timeout){for(unsigned i=0;i<512;i++)mem(id,false)[off+i]=flash(page,off+i);for(unsigned i=0;i<6;i++)mem(id,false)[2176+i]=flash(page,2048+sector*6+i);for(unsigned i=0;i<10;i++)mem(id,false)[2182+i]=flash(page,2048+24+sector*10+i);}
  }
 }
}
static void dma_free_noncoherent(struct device *d,size_t len,void *v,dma_addr_t dma,int dir){(void)d;assert(len==4096&&dir==DMA_BIDIRECTIONAL);unsigned off,id=find(dma,&off);assert(id&&!off&&v==cpu[id-1]);assert(!active->poisoned&&!active->dma_active&&active->read_buf[id-1].owner==NAND_BUF_CPU);freed|=1U<<id;}
static void dma_free_coherent(struct device *d,size_t len,void *v,dma_addr_t dma){(void)d;assert(len==4096&&v==coherent&&dma==0x100000);assert(!active->poisoned&&!active->dma_active);freed|=1;}
static u64 ktime_get_ns(void){return ticks+=1000;}
static void udelay(unsigned us){ticks+=(u64)us*1000;}
#define read_poll_timeout_atomic(op,v,condition,delay,bound,before,...) \
 ({int r=-ETIMEDOUT;for(unsigned poll_i=0;poll_i<8;poll_i++){v=op(__VA_ARGS__);if(condition){r=0;break;}}r;})
#define read_poll_timeout read_poll_timeout_atomic
#define cond_resched() do{assert(active->lock.locked&&!active->dma_active);schedules++;}while(0)
static void init(struct phoebus_nand *n,unsigned buffers){
 memset(n,0,sizeof(*n));memset(coherent,0xaa,sizeof coherent);memset(cpu,0xdd,sizeof cpu);memset(physical,0xcc,sizeof physical);memset(page_for_buf,0,sizeof page_for_buf);
 n->sn=(void*)1;n->ecc=(void*)2;n->buf=coherent;n->dma=0x100000;n->mtd.priv=n;n->read_width=2;
 for(unsigned i=0;i<buffers;i++){n->read_buf[i].cpu=cpu[i];n->read_buf[i].dma=0x200000+i*0x100000;n->read_buf[i].owner=NAND_BUF_CPU;}
 active=n;cs=1;column=last_op=feature=dma_address=dma_len=ecc_address=ecc_tag=ecc_status=0;
 nand_pending=nand_polls=overlaps=device_syncs=cpu_syncs=commands=schedules=0;
 nand_timeout=bch_timeout=array_timeout=controller_timeout=uncorrectable=false;correction=freed=0;ticks=0;delay_page=busy_samples=0;stuck_cs=false;
}
'''
suffix = r'''
static void output(struct phoebus_nand *n,unsigned buffers,int mode){
 u8 data[6144],oob[192];init(n,buffers);struct mtd_oob_ops ops={.mode=mode,.datbuf=data,.len=6144,.oobbuf=oob,.ooblen=mode==MTD_OPS_AUTO_OOB?60:192};
 assert(nand_read_oob(&n->mtd,0,&ops)==0);assert(ops.retlen==6144&&ops.oobretlen==ops.ooblen);assert(!n->dma_active&&!nand_pending&&!n->lock.locked&&!n->fast_read);
 for(unsigned i=0;i<6144;i++)assert(data[i]==flash(i/2048,i%2048));
 unsigned avail=mode==MTD_OPS_AUTO_OOB?20:64,start=mode==MTD_OPS_AUTO_OOB?2:0;
 for(unsigned i=0;i<ops.ooblen;i++)assert(oob[i]==flash(i/avail,2048+start+i%avail));
 if(buffers==2&&mode!=MTD_OPS_RAW)assert(overlaps>0);
 if(buffers)assert(cpu_syncs>0&&device_syncs>0);
 assert(schedules==3);
}
int main(void){
 struct phoebus_nand n;
 for(unsigned buffers=0;buffers<=2;buffers++)for(int mode=0;mode<=2;mode++)output(&n,buffers,mode);
 init(&n,2);assert(sn_cache_begin(&n,(struct nand_read_buf*)1)==-EINVAL);assert(!commands);assert(bch_decode_buffer(&n,(struct nand_read_buf*)1)==-EBUSY);
 u8 data[8192];struct mtd_oob_ops ops={.mode=MTD_OPS_PLACE_OOB,.datbuf=data,.len=4097};
 init(&n,2);assert(!nand_read_oob(&n.mtd,7,&ops));for(unsigned i=0;i<4097;i++)assert(data[i]==flash((i+7)/2048,(i+7)%2048));
 /* A busy status sampled just before a long preemption is stale on resume.
  * The next observation must distinguish ready from genuinely stuck. */
 for(unsigned delayed=0;delayed<=1;delayed++){
  init(&n,2);delay_page=delayed;busy_samples=1;
  assert(!nand_read_oob(&n.mtd,2047,&ops));
  assert(!n.poisoned&&!n.timeouts&&n.late_ready==1&&!busy_samples&&ops.retlen==ops.len);
  for(unsigned i=0;i<ops.len;i++)assert(data[i]==flash((i+2047)/2048,(i+2047)%2048));
 }
 /* Unaligned, single-page UBIFS node read. No page command replay. */
 init(&n,2);busy_samples=1;ops.len=1243;
 assert(!nand_read_oob(&n.mtd,792,&ops)&&ops.retlen==1243);
 assert(n.late_ready==1&&!n.poisoned&&n.dma_pages==1&&schedules==1);
 for(unsigned i=0;i<ops.len;i++)assert(data[i]==flash(0,i+792));
 init(&n,2);stuck_cs=true;
 assert(nand_read_oob(&n.mtd,0,&ops)==-ETIMEDOUT&&n.poisoned&&n.timeouts==1);
 assert(!commands&&!ops.retlen&&!n.dma_active);
 init(&n,2);array_timeout=true;
 assert(nand_read_oob(&n.mtd,0,&ops)==-ETIMEDOUT&&n.poisoned&&n.timeouts==1);
 assert(!ops.retlen&&!n.dma_active&&cs==1);
 init(&n,2);busy_samples=2;
 assert(nand_read_oob(&n.mtd,0,&ops)==-ETIMEDOUT&&n.poisoned&&n.timeouts==1);
 assert(!busy_samples&&!ops.retlen&&!n.dma_active&&cs==1&&!n.late_ready);
 puts("PASS preempted busy sample, read-ahead, persistent array timeout");
 init(&n,2);ops.len=4096;assert(nand_read_oob(&n.mtd,CHIP_BYTES-2048,&ops)==-EINVAL&&ops.retlen==2048&&!nand_pending);
 init(&n,2);uncorrectable=true;ops.len=6144;assert(nand_read_oob(&n.mtd,0,&ops)==-EBADMSG&&ops.retlen==6144);assert(n.mtd.ecc_stats.failed==12&&!n.dma_active);
 init(&n,2);bch_timeout=true;assert(nand_read_oob(&n.mtd,0,&ops)==-ETIMEDOUT&&n.poisoned);assert(n.read_buf[0].owner==NAND_BUF_BCH);assert(!n.dma_active&&n.read_buf[1].owner==NAND_BUF_CPU);unsigned before=commands;assert(nand_read_oob(&n.mtd,0,&ops)==-EIO&&commands==before);
 init(&n,2);nand_timeout=true;assert(nand_read_oob(&n.mtd,0,&ops)==-ETIMEDOUT&&n.poisoned&&n.dma_active);assert(n.read_buf[0].owner==NAND_BUF_NAND);
 for(unsigned sector=0;sector<4;sector++)for(unsigned bits=1;bits<=6;bits++){
  init(&n,2);assert(!sn_read_page(&n,0,&n.read_buf[0]));cpu[0][sector*512+16]^=(1U<<bits)-1;correction=bits;
  assert(bch_decode_buffer(&n,&n.read_buf[0])==(int)bits);for(unsigned i=0;i<2112;i++)assert(cpu[0][i]==flash(0,i));assert(n.read_buf[0].owner==NAND_BUF_CPU);
 }
 init(&n,2);assert(!sn_read_page(&n,7,&n.read_buf[0]));cpu[0][13]^=1;assert(bch_decode_buffer(&n,&n.read_buf[0])==1);for(unsigned i=0;i<2112;i++)assert(cpu[0][i]==255);
 init(&n,0);assert(!sn_page(&n,0));assert(!bch_decode(&n));assert(!sn_load_page(&n,0));u8 marker;assert(!sn_cache_read(&n,2048,&marker,1)&&marker==255);
 init(&n,2);sn_free_buffers(&n);assert(freed==7);
 init(&n,2);n.poisoned=true;sn_free_buffers(&n);assert(!freed);
 init(&n,2);n.dma_active=true;sn_free_buffers(&n);assert(!freed);
 init(&n,2);n.read_buf[1].owner=NAND_BUF_BCH;sn_free_buffers(&n);assert(!freed&&n.poisoned);
 puts("PASS Linux NAND: DMA ownership/partial sync, parallel BCH, raw/place/auto OOB, zero/one/two cached buffers, bounds, ECC errors, 24 corrections, erased correction and timeout quarantine");
}
'''
with tempfile.TemporaryDirectory() as directory:
    work=Path(directory)
    text=prefix+region('#define PAGE_BYTES','enum nand_buf_owner')+region('enum nand_buf_owner','#ifdef CONFIG_RTL9607C_SINGLE_UBI_LAYOUT')+model+region('static int sn_wait(', '/* Physical controller guard')+region('static void sn_free_buffers(', 'static int phoebus_nand_probe(')+suffix
    (work/'test.c').write_text(text)
    subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-Wno-unused-parameter','-fsanitize=address,undefined','-o',str(work/'test'),str(work/'test.c')],check=True)
    subprocess.run([str(work/'test')],check=True)
# Read-only optimization must preserve the complete existing programming layer.
if args.baseline:
    baseline = args.baseline.read_text()
    for begin,end in (('/* Physical controller guard','static int nand_isbad('),
                      ('static const struct mtd_partition stock_parts[]','/* The GPL driver')):
        a=baseline.index(begin);b=baseline.index(end,a)
        assert baseline[a:b] == region(begin,end), 'programming policy or implementation changed'
    print('PASS unchanged coherent programming/erase path and fixed partition write policy')
if __name__ == '__main__':
    print('Read-path source is exercised directly; no target device is opened.')
