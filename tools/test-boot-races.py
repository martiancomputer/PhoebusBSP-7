#!/usr/bin/env python3
"""Run the changed scheduler and link-handler C paths with controlled interleavings."""
from pathlib import Path
import subprocess, sys, tempfile
root = Path(__file__).resolve().parents[1]
k = Path(sys.argv[1]) if len(sys.argv)>1 else root/'build/linux-7.4-rc5'
sched = (k/'kernel/sched/core.c').read_text()
nic = Path('drivers/net/ethernet/realtek/rtl86900/nicDriver/re8686_rtl9607c.c')
driver = (k/nic).read_text()
assert driver == (root/'overlay'/nic).read_text()
def extract(text, begin, end):
    start = text.index(begin)
    return text[start:text.index(end,start)]
source = r'''
#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#define READ_ONCE(x) (x)
#define WRITE_ONCE(x,v) ((x)=(v))
#define likely(x) (x)
struct irq_work { void (*func)(struct irq_work *); };
struct cpumask {unsigned int n;};
struct mm_mm_cid {
 unsigned users, mode, pcpu_thrs, nr_cpus_allowed, update_deferred;
 bool irq_work_published;
 int lock, mutex, work;
 struct irq_work irq_work;
};
struct mm_struct {struct mm_mm_cid mm_cid; struct cpumask mask;};
struct task_struct {struct mm_struct *mm; struct {int active;} mm_cid;};
static struct task_struct *current;
static int irq_syncs, cancels, queues, racing, lock_depth;
static void acquire(int *p) {assert(!*p);*p=1;lock_depth++;}
static void release(int **p){assert(**p);**p=0;lock_depth--;}
#define guard(kind) int *held __attribute__((cleanup(release))) = take
static int *take(int *p) {
 if (racing) {current->mm->mm_cid.users=0; racing=0;}
 acquire(p);return p;
}
#define scoped_guard(kind,ptr) for (int *g __attribute__((cleanup(release)))=take(ptr), once=1;once;once=0)
#define mm_cpus_allowed(mm) (&(mm)->mask)
#define cpumask_weighted_or(a,b,c) ((a)->n=(c)->n)
#define __mm_update_max_cids(m) ((void)(m))
#define cid_on_cpu(m) (m)
#define mm_cid_calc_pcpu_thrs(mc) 3
#define mm_cid_fixup_cpus_to_tasks(m) ((void)0)
#define mm_drop_cid_on_cpu(m,p) ((void)0)
#define mm_cid_transit_to_task(t,p) ((void)0)
static void mm_cid_irq_work(struct irq_work *work){(void)work;}
static void irq_work_queue(struct irq_work *w){
 assert(lock_depth && w->func==mm_cid_irq_work && current->mm->mm_cid.users);queues++;
}
static void irq_work_sync(struct irq_work *w){assert(!lock_depth && w->func);irq_syncs++;}
static void cancel_work_sync(int *w){(void)w;assert(!lock_depth && irq_syncs>cancels);cancels++;}
static int sched_mm_cid_remove_user(struct task_struct *t){
 assert(lock_depth==2); t->mm_cid.active=0;return --t->mm->mm_cid.users;
}
#define __sched_mm_cid_exit(t) sched_mm_cid_remove_user(t)
'''
source += extract(sched,'static inline void mm_update_cpus_allowed(struct mm_struct *mm, const struct cpumask *affmsk)\n{','static inline void mm_cid_complete_transit')
source += extract(sched,'void sched_mm_cid_exit(struct task_struct *t)\n{','void sched_mm_cid_before_execve')
source += r'''
static void test_cid(void) {
 struct mm_struct m={0};
 m.mm_cid.irq_work.func=mm_cid_irq_work;
 struct task_struct t={&m,{1}};
 current=&t;
 struct cpumask mask={4};
 m.mm_cid.users=1;
 sched_mm_cid_exit(&t);
 assert(!irq_syncs&&!cancels&&!lock_depth&&!m.mm_cid.users);
 m.mm_cid.mode=1;m.mm_cid.users=1;racing=1;
 mm_update_cpus_allowed(&m,&mask);
 assert(!queues&&!lock_depth&&!m.mm_cid.irq_work_published && m.mm_cid.irq_work.func==mm_cid_irq_work);
 m.mm_cid.users=2;t.mm_cid.active=1;
 mm_update_cpus_allowed(&m,&mask);
 assert(queues==1&&!lock_depth&&m.mm_cid.irq_work_published);
 mask.n=5;mm_update_cpus_allowed(&m,&mask);
 assert(queues==1);
 sched_mm_cid_exit(&t);assert(!irq_syncs&&!cancels&&!lock_depth);
 m.mm_cid.update_deferred=0;
 t.mm_cid.active=1;
 sched_mm_cid_exit(&t);assert(irq_syncs==1&&cancels==1&&!lock_depth);
 /* An unsuccessful exec can return to the original mm. */
 m.mm_cid.users=1;t.mm_cid.active=1;
 sched_mm_cid_exit(&t);assert(irq_syncs==2&&cancels==2&&!lock_depth);
}
enum {SW_PORT_NUM=11, PORT_LINKUP=1, INTR_STATUS_LINKUP=1,INTR_STATUS_LINKDOWN=2,
      RT_ERR_OK=0, MSG_TYPE_LINK_CHANGE=9};
typedef unsigned char u8;
typedef int rtk_port_linkStatus_t;
struct net_device {unsigned txPortMask; bool up;};
struct { struct net_device *phy_dev; u8 status; } LCDev_mapping[SW_PORT_NUM];
typedef struct {unsigned intrType,intrBitMask,intrSubType;} intrBcasterMsg_t;
#define DEFINE_MUTEX(x) int x
#define mutex_lock(p) acquire(p)
#define mutex_unlock(p) do {int *tmp=(p);release(&tmp);} while (0)
#define IS_LAN_PORT(p) ((p)==6)
#define DEVPRIV(d) (d)
#define BIT(x) (1U << (x))
#define netif_carrier_ok(d) ((d)->up)
static int link, error, changes;
static int rtk_port_link_get(unsigned p,int *v){assert(p==6&&lock_depth);*v=link;return error;}
static void netif_carrier_on(struct net_device *d){d->up=true;changes++;}
static void netif_carrier_off(struct net_device *d){d->up=false;changes++;}
'''
source += extract(driver,'static DEFINE_MUTEX(rtl_link_lock);','// Handle Link Change Interrupt for Netlink')
source += r'''
int main(void){
 test_cid();
 struct net_device dev={BIT(6),false};
 intrBcasterMsg_t msg={MSG_TYPE_LINK_CHANGE,6,INTR_STATUS_LINKUP};
 link=1;gmacintr_notifier_link_change(&msg);
 LCDev_mapping[6].phy_dev=&dev;
 rtl_refresh_link(6,0);
 assert(dev.up&&changes==1);
 msg.intrSubType=INTR_STATUS_LINKDOWN;
 gmacintr_notifier_link_change(&msg);
 assert(dev.up&&changes==1);
 link=0;msg.intrSubType=INTR_STATUS_LINKUP;
 gmacintr_notifier_link_change(&msg);assert(!dev.up&&changes==2);
 error=-1;rtl_refresh_link(6,0);assert(!dev.up);
 gmacintr_notifier_link_change(&msg);assert(dev.up&&changes==3);
 dev.txPortMask=BIT(3);error=0;
 rtl_refresh_link(6,0);rtl_refresh_link(100,0);
 assert(dev.up&&changes==3&&!lock_depth);
 puts("PASS CID unused/queued/completing/failed-exec and link registration, delayed IRQ, down/up, read failure, mapping");
}
'''
with tempfile.TemporaryDirectory() as tmp:
    path=Path(tmp)/'test'
    subprocess.run(['cc','-O2','-Wall','-Wextra','-Werror','-fsanitize=undefined','-x','c','-','-o',path],input=source,text=True,check=True)
    subprocess.run([path],check=True)
