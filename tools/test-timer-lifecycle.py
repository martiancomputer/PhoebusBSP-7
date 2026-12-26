#!/usr/bin/env python3
"""Exercise the LX and FleetConntrack lifecycle functions using fake hardware."""
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1] / 'overlay/drivers'
lx = (root / 'clocksource/timer-rtl-otto.c').read_text()
fc = (root / 'net/ethernet/realtek/rtl86900/FleetConntrackDriver/src/rtk_fc_helper_ps.c').read_text()
assert 'IRQF_PERCPU | IRQF_TIMER | IRQF_NO_AUTOEN' in lx
assert 'rttm_cpu_starting, rttm_cpu_dying' in lx
code = r'''
#include <assert.h>
#include <errno.h>
#include <stdlib.h>
#include <stdbool.h>
struct clock_event_device { int cpumask; };
struct timer_of {
 struct clock_event_device clkevt;
 struct { int irq; } of_irq;
 struct { int base; } of_base;
};
static struct timer_of rttm_to;
static int step, fail;
#define per_cpu_ptr(x,c) (x)
#define cpumask_of(c) (c)
#define RTTM_DEBUG(x) ((void)0)
#define irq_force_affinity(i,c) (fail)
#define clockevents_config_and_register(e,h,a,b) assert(step++==0)
#define enable_irq(i) assert(step++==1)
#define rttm_enable_irq(b) assert(step++==2)
#define disable_irq_nosync(i) assert((i)==0 && step++==3)
#define rttm_disable_irq(b) assert(step++==4)
#define rttm_stop_timer(b) assert(step++==5)
struct kmem_cache { int count; };
typedef struct { unsigned char bytes[24]; } rtk_fc_timer_list_t;
static struct kmem_cache pool;
#define kmem_cache_create(n,s,a,f,c) (fail ? NULL : &pool)
#define kmem_cache_destroy(c) assert((c)==&pool && !(c)->count)
#define GFP_ATOMIC 1
#define kmem_cache_zalloc(c,f) ((c)->count++, calloc(1,sizeof(rtk_fc_timer_list_t)))
#define kmem_cache_free(c,p) ((c)->count--,free(p))
'''
code += lx[lx.index('static int rttm_cpu_starting'):lx.index('static int __init rttm_probe')]
code += fc[fc.index('static struct kmem_cache *fc_timer_cache'):fc.index('int rtk_fc_mgr_skipHwlookUp_stat_set')]
code += r'''
int main(void) {
 fail=1;
 assert(rttm_cpu_starting(3)==-EINVAL && !step);
 assert(rtk_fc_timer_cache_init()==-ENOMEM);
 fail=0;
 for (unsigned int i=0;i<4;i++) {
  step=0;
  assert(!rttm_cpu_starting(i));
  assert(!rttm_cpu_dying(i) && step==6);
  assert(!rtk_fc_timer_cache_init());
  rtk_fc_timer_list_t *p=rtk_fc_mgr_timer_list_kmalloc();
  assert(p && !p->bytes[0] && pool.count==1);
  rtk_fc_mgr_timer_list_kfree(NULL);
  rtk_fc_mgr_timer_list_kfree(p);
  rtk_fc_timer_cache_exit();
  assert(!fc_timer_cache);
 }
}
'''
with tempfile.TemporaryDirectory() as tmp:
    exe = Path(tmp) / 'lifecycle'
    subprocess.run(['cc', '-Wall', '-Werror', '-x', 'c', '-', '-o', exe],
                   input=code, text=True, check=True)
    subprocess.run([exe], check=True)
print('PASS LX affinity failure, startup and teardown order, FC timer cache lifecycle')
