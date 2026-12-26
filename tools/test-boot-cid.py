#!/usr/bin/env python3
"""Verify the scheduler guard and the WAN setup paths without accessing hardware."""
from pathlib import Path
import subprocess
import sys
import tempfile

bsp = Path(__file__).resolve().parents[1]
kernel = Path(sys.argv[1]) if len(sys.argv) == 2 else bsp/'build/linux-7.4-rc5'
switch = Path('drivers/net/ethernet/realtek/rtl86900/sdk/src/dal/rtl9607c/dal_rtl9607c_switch.c')
source = (kernel/switch).read_text()
assert source == (bsp/'overlay'/switch).read_text()
assert 'phoebus_wan_poll_thread' not in source
assert 'device_initcall_sync(phoebus_sds_bringup);' in source
symbols = (kernel/'System.map').read_text().splitlines()
def order(name):
    matches = [i for i,line in enumerate(symbols) if '__initcall' in line and line.endswith(name)]
    assert len(matches)==1, name
    return matches[0]
assert order('rtk_sdk_init6') < order('intr_bcaster_init6') < order('rtk_gmac_driver_init6') < order('phoebus_sds_bringup6s')
assert not any(l.endswith(' phoebus_wan_poll_thread') for l in symbols)
core = (kernel/'kernel/sched/core.c').read_text()
assert core.count('irq_work_queue(&mc->irq_work)')==1
queue = core[core.index('static inline void mm_update_cpus_allowed(struct mm_struct *mm, const struct cpumask *affmsk)'):core.index('static inline void mm_cid_complete_transit')]
exit_fn = core[core.index('void sched_mm_cid_exit(struct task_struct *t)'):core.index('void sched_mm_cid_before_execve')]
def ordered(text,*steps):
    i=0
    for s in steps:
        i=text.index(s,i)+len(s)
ordered(queue,'guard(raw_spinlock)(&mc->lock);','if (!mc->users)','return;',
        'mc->irq_work_published = true;', 'irq_work_queue(&mc->irq_work);')
ordered(exit_fn,'/* Last user */','scoped_guard(raw_spinlock_irq','sched_mm_cid_remove_user(t);',
        'if (!mm->mm_cid.irq_work_published)','return;', 'irq_work_sync(', 'cancel_work_sync(')
assert 'mm->mm_cid.irq_work = IRQ_WORK_INIT_HARD(mm_cid_irq_work);' in core
assert 'mc->irq_work.func =' not in core
assert core.count('mm->mm_cid.irq_work_published = false;') == 1
assert core.count('schedule_work(&mm->mm_cid.work)')==1
assert 'synchronize_rcu();' in (kernel/'kernel/irq_work.c').read_text()
print('PASS CID queue publication and last-user ordering, original RCU drain retained')

def between(a,b):
    return source[source.index(a):source.index(b,source.index(a))]
code = '''
#include <stdint.h>
#include <assert.h>
#include <stdbool.h>
#include <errno.h>
typedef uint32_t uint32;
typedef uint16_t uint16;
typedef uint8_t uint8;
typedef int rtk_enable_t;
enum { ENABLED=1, DISABLED=0, RT_ERR_OK=0, PHOEBUS_WAN_PORT=6,
       LAN_SDS_MODE_SGMII_MAC=3, LAN_SDS_NWAY_AUTO=0, PHOEBUS_EXT_WAN_BMCR_UP=0x1140 };
#define __init
#define pr_info(...) ((void)0)
#define pr_err(...) ((void)0)
static int phoebus_sds_num, calls, fail, forced;
static bool wan_sds_ready;
static int step(void) {return ++calls==fail;}
static int rtk_port_serdesMode_set(int lane,int v){assert(lane==0 && v==3);return step();}
static int rtk_port_serdesMode_get(int lane,uint8 *v){assert(!lane);*v=3;return step();}
static int rtk_port_serdesNWay_set(int lane,int v){assert(!lane && !v);return step();}
static int rtk_port_serdesNWay_get(int lane,uint8 *v){assert(!lane);*v=0;return step();}
static int rtk_port_macForceAbilityState_set(int port,int v){assert(port==6&&!v);return step();}
static int rtk_port_macForceAbilityState_get(int port,int *v){assert(port==6);*v=forced;return step();}
'''
code += between('static bool phoebus_wan_preserve','static int32\n_dal_rtl9607c_switch_phyPower_set')
code += between('static int phoebus_wan_auto(void)','device_initcall_sync(')
code += '''
int main(void) {
 assert(phoebus_wan_preserve(0,0,1,1,0x1140));
 assert(!phoebus_wan_preserve(0xff,0,1,1,0x1140));
 assert(!phoebus_wan_preserve(0,6,1,1,0x1140));
 assert(!phoebus_wan_preserve(0,0,1,2,0x1140));
 assert(!phoebus_wan_preserve(0,0,1,1,0x1940));
 assert(!phoebus_wan_preserve(0,0,1,1,0xffff));
 phoebus_sds_num=-1;
 assert(!phoebus_sds_bringup() && !calls && !wan_sds_ready);
 phoebus_sds_num=0;
 assert(!phoebus_sds_bringup() && calls==6 && wan_sds_ready);
 for(fail=1;fail<=6;fail++){calls=0;assert(phoebus_sds_bringup()==-EIO && calls==fail);}
 forced=1;calls=0;fail=0;
 assert(phoebus_sds_bringup()==-EIO);
}
'''
with tempfile.TemporaryDirectory() as tmp:
    exe=Path(tmp)/'wan'
    subprocess.run(['cc','-Werror','-Wall','-Wextra','-x','c','-','-o',exe],input=code,text=True,check=True)
    subprocess.run([exe],check=True)
print('PASS WAN cold and repeat initialization decisions, in-band setup, readback failures and linked init order')
