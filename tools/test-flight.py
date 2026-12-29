#!/usr/bin/env python3
"""Host or MIPS cross-check of the real RTL flight recorder with inert hardware."""
import os
from pathlib import Path
import subprocess as sp
import tempfile

root = Path(__file__).resolve().parents[1] / 'overlay'
arch = root/'arch/mips/rtl9607c'
source = (arch/'flight.c').read_text()
watch = (arch/'luna_watchdog.c').read_text()
timer = (root/'drivers/clocksource/timer-rtl-otto.c').read_text()
header = (root/'include/linux/rtl9607c-flight.h').read_text()


def extract(src, start):
    a = src.index(start)
    return src[a:src.index('\n}',a)+3]+'\n'


assert not any(word in source for word in ('schedule_timeout','mod_timer(', 'queue_work(', 'kthread_create', 'kernel_write(', 'writel('))
assert 'rtl_flight_early(' in (arch/'setup.c').read_text()
assert 'rtl_flight_fault(' in (arch/'fault-context.c').read_text()
prelude = r'''
#include <assert.h>
#include <stdint.h>
#include <stddef.h>
#include <limits.h>
#include <stdbool.h>
#include <string.h>
#include <stdio.h>
typedef uint32_t u32;
typedef uint8_t u8;
static u32 crc32_le(u32 x, const u8 *p,size_t n){
 while(n--){
  x ^= *p++;
  for(int j=0;j<8;j++)x=(x>>1)^((x&1)?0xedb88320U:0);
 }
 return x;
}
typedef int atomic_t;
#define __init
#define __initdata
#define __ro_after_init
#define ____cacheline_aligned
#define RTL_FLIGHT_ENABLED
#define NR_CPUS 4
#define PAGE_SIZE 4096
#define SZ_256M (256u << 20)
#define BIT(i) (1u<<(i))
#define U32_MAX UINT32_MAX
#define ATOMIC_INIT(i) (i)
#define atomic_inc_return(a) (++*(a))
static int atomic_xchg(int *p,int v){int old=*p;*p=v;return old;}
#define READ_ONCE(x) (x)
#define WRITE_ONCE(x,v) ((x)=(v))
#define mb() __sync_synchronize()
#undef static_assert
#define static_assert(x) _Static_assert(x,#x)
#define NSEC_PER_MSEC 1000000
#define div_u64(x,y) ((x)/(y))
static unsigned clock_ms, mhz=900, switches[4], kicks, irq_count;
static unsigned cpu_id;
static int busy,small,fail;
#define ktime_get_mono_fast_ns() ((uint64_t)clock_ms * NSEC_PER_MSEC)
#define nr_context_switches_cpu(i) switches[i]
#define cpu_possible(i) ((i)<4)
#define raw_smp_processor_id() cpu_id
#define __pa_symbol(x) (56u<<20)
#define memblock_is_region_memory(a,b) (!small)
#define memblock_is_region_reserved(a,b) busy
#define memblock_reserve(a,b) fail
static _Alignas(64) unsigned char page[PAGE_SIZE];
#define CKSEG1ADDR(a) page
#define pr_info(...) do { if(0) printf(__VA_ARGS__); }while(0)
#define pr_warn(...) pr_info(__VA_ARGS__)
#define pr_emerg_once(...) pr_info(__VA_ARGS__)
#define seq_printf(m,...) pr_info(__VA_ARGS__)
#define NOTIFY_DONE 0
#define NOTIFY_OK 1
#define CPUFREQ_POSTCHANGE 1
#define cpufreq_register_notifier(a,b) 0
#define atomic_notifier_chain_register(a,b) 0
#define register_reboot_notifier(a) 0
#define proc_create_single(...) 1
#define subsys_initcall(x)
struct notifier_block { int (*notifier_call)(struct notifier_block*,unsigned long,void*);int priority;};
struct seq_file {int x;};
static int reads;
u32 pll_ocp_freq_mhz(void){reads++;return mhz;}
static unsigned wtd_count,debug_mask,_debug_rtk_wdt_,kick_wdg_time=5;
#define for_each_online_cpu(i) for(i=0;i<4;i++)
#define test_bit(i,b) ((b)&BIT(i))
#define clear_bit(i,b) ((b)&=~BIT(i))
#define RTK_WDG_KICK() (kicks++)
#define printk(...) pr_info(__VA_ARGS__)
#define smp_processor_id() cpu_id
typedef int irqreturn_t;
struct clock_event_device {void (*event_handler)(struct clock_event_device*);};
struct timer_of {struct {void *base;} of_base;} device;
#define to_timer_of(x) (&device)
#define rttm_ack_irq(x) (irq_count++)
#define RTTM_DEBUG(x)
#define unlikely(x) (x)
#define jiffies clock_ms
#define IRQ_HANDLED 1
static unsigned handled;
static void handle(struct clock_event_device *evt){handled++;}
'''
main = r'''
int main(void){
 struct clock_event_device evt={handle};
 small=1;rtl_flight_early(13,1);assert(!reserved);
 small=0;busy=1;rtl_flight_early(13,1);assert(!reserved);
 busy=0;fail=-1;rtl_flight_early(13,1);assert(!reserved);
 fail=0;rtl_flight_early(13,1);assert(reserved);
 memset(page,0x5a,sizeof(page));flight_init();
 assert(!previous.seq && !exception.seq && marker==13 && marker_valid);
 assert(sizeof(struct slot)*SLOTS<=sizeof(page));
 for(unsigned mask=0;mask<16;mask++){
   wtd_count=mask;
   unsigned before=kicks;clock_ms+=5000;
   CHECK_CPUS_AND_KICK();
   assert(last_mask==((~mask)&14));
   assert(kicks==before+((mask&14)==14));
   assert(wtd_count==(((mask&14)==14)?0:mask));
 }
 wtd_count=6;CHECK_CPUS_AND_KICK();assert(streak==1 && last_mask==8);
 CHECK_CPUS_AND_KICK();assert(streak==2 && last_mask==8);
 wtd_count=14;CHECK_CPUS_AND_KICK();assert(!streak && !last_mask);
 assert(reads==1);
 cpu_id=3;clock_ms=UINT32_MAX-500;
 rttm_timer_interrupt(12,&evt);
 assert(irq_count==1 && handled==1 && rtl_ticks[3].enter==1 && rtl_ticks[3].leave==1);
 evt.event_handler=NULL;rttm_timer_interrupt(12,&evt);
 assert(irq_count==2 && handled==1 && rtl_ticks[3].null_handler==1);
 cpu_id=0;rtl_flight_beat(0,0,5);
 clock_ms+=5000;rtl_flight_beat(1,0,5);assert(!leader_late);
 clock_ms+=6000;rtl_flight_beat(1,0,5);assert(leader_late);
 rtl_flight_beat(0,0,5);assert(!leader_late);
 mhz=1200;rate_event(&rate_nb,CPUFREQ_POSTCHANGE,NULL);assert(current_mhz==1200);
 mhz=900;rate_event(&rate_nb,CPUFREQ_POSTCHANGE,NULL);assert(current_mhz==900);
 switches[3]=421;cpu_id=3;
 rtl_flight_fault(100,200);rtl_flight_fault(301,402);
 terminal(&panic_nb,0,NULL);
 terminal(&reboot_nb,0,NULL);
 struct record test=ram[RESTART_SLOT].data;
 assert(valid_record(&test));test.v[0].beats++;assert(!valid_record(&test));
 ram[RESTART_SLOT].valid=0;
 flight_init();
 assert(previous.reason==PANIC && exception.reason==OOPS && exception.epc==100);
 assert(exception.v[3].switches==421 && exception.mhz==900);
 previous=(struct record){};exception=(struct record){};
 flight_init();assert(!previous.seq && !exception.seq);
 printf("PASS masks, kicks, wrap, IRQ/null, coordinator, frequency, fault, panic, torn record, replay once, bytes=%zu\n",sizeof(struct slot)*SLOTS);
}
'''
code = (prelude + extract(header,'struct rtl_tick_sample {') +
        source[source.index('#define LOG_PAGE'):source.rindex('#endif')] +
        extract(watch,'static void CHECK_CPUS_AND_KICK(') +
        extract(timer,'static irqreturn_t rttm_timer_interrupt(') + main)
with tempfile.TemporaryDirectory() as tmp:
    binary = Path(tmp)/'check'
    cc = os.environ.get('FLIGHT_CC','cc')
    flags = ['-fsanitize=address,undefined'] if cc=='cc' else ['-static']
    sp.run([cc, '-std=gnu11','-O2','-Werror=implicit-function-declaration',
            *flags,'-x','c','-','-o',binary],input=code,text=True,check=True)
    sp.run(([os.environ['QEMU_MIPS']] if cc!='cc' else [])+[binary],check=True)
