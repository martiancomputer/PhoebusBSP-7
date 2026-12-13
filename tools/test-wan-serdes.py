#!/usr/bin/env python3
"""Replay observed RTL9607Cv2 SerDes words and sticky IRQs against the driver."""
from pathlib import Path
import subprocess
import tempfile

base = Path(__file__).resolve().parents[1]
path = base/'overlay/drivers/net/ethernet/realtek/rtl86900'
src = (path/'sdk/src/dal/rtl9607c/dal_rtl9607c_switch.c').read_text()
nic = (path/'nicDriver/re8686_rtl9607c.c').read_text()
assert 'rtl9607c_wan_link_open();' in nic
assert 'phoebus_wan_poll_thread' not in src
def part(start, stop):
    a = src.index(start)
    return src[a:src.index(stop, a)]

code = r'''
#include <stdint.h>
#include <stdbool.h>
#include <assert.h>
#include <errno.h>
#include <string.h>
#include <stdio.h>
#define BIT(n) (1U<<(n))
#define pr_err_ratelimited(...) ((void)0)
#define pr_warn_ratelimited(...) ((void)0)
#define pr_err(...) ((void)0)
#define pr_info(...) ((void)0)
#define DEFINE_MUTEX(m) int m
#define mutex_lock(m) do {assert(!in_irq && !*(m)); *(m)=1;} while (0)
#define mutex_unlock(m) do {assert(*(m)); *(m)=0;} while (0)
typedef uint32_t uint32;
typedef int int32;
typedef int rtk_port_speed_t;
typedef int rtk_port_duplex_t;
typedef struct { int speed, duplex, linkStatus, txFc, rxFc, unrelated; } rtk_port_macAbility_t;
#define osal_memset memset
enum {RT_ERR_OK=0, ENABLED=1, PORT_LINKDOWN=0, PORT_LINKUP=1,
      PORT_SPEED_10M=0,PORT_SPEED_100M=1,PORT_SPEED_1000M=2,
      PORT_HALF_DUPLEX=0,PORT_FULL_DUPLEX=1,PHOEBUS_WAN_PORT=6,
      INTR_TYPE_SERDES=9,RTL9607C_HSG0_FIB_REG5r=5,
      RTL9607C_HSG0_FIB_EXT_REG22r=22,RTL9607C_SDS_FIB_STATUSr=90,
      REG_ARRAY_INDEX_NONE=-1};
static uint32 status, word, latch;
static int masks, installs, clears, in_irq, pending, attempts, fail_ack;
static void (*handler)(void);
static rtk_port_macAbility_t mac={.unrelated=77};
struct work_struct { int dummy; };
#define DECLARE_DELAYED_WORK(name,fn) void (*name)(struct work_struct *)=fn
#define msecs_to_jiffies(n) (n)
#define mod_delayed_work(q,w,d) do {assert(*(w)==wan_sds_update);pending=1;assert((d)==0||(d)==100);} while (0)
static int reg_read(int r,uint32 *v) {
 assert(r==5||r==22);
 if(r==5)assert(!in_irq);
 *v=r==5?word:latch;return 0;
}
static int reg_array_read(int r,int lane,int unused,uint32 *v) {
 assert(!in_irq&&r==90&&lane==1&&unused==-1);*v=status;return 0;
}
static int reg_write(int r,uint32 *v) {
 assert(r==22);
 if(fail_ack&&(*v&5))return -1;
 latch=(*v&~7u)|(latch&7u&~*v);return 0;
}
static int rtk_irq_isr_register(int type,void (*fn)(void)) {
 assert(type==9&&!in_irq);handler=fn;installs++;return 0;
}
static int rtk_intr_imr_set(int type,int on) {
 assert(handler&&type==9&&on==1);masks++;return 0;
}
static int rtk_intr_ims_clear(int type) {assert(type==9&&in_irq);clears++;return 0;}
static int phoebus_wan_state_get(void) {assert(!in_irq);attempts++;return -1;}
static int rtk_port_macForceAbility_get(int p,rtk_port_macAbility_t *a) {
 assert(!in_irq&&p==6);*a=mac;return 0;
}
static int rtk_port_macForceAbility_set(int p,rtk_port_macAbility_t a) {
 assert(!in_irq&&p==6&&a.unrelated==77);mac=a;return 0;
}
static int rtk_port_macForceAbilityState_set(int p,int on) {
 assert(!in_irq&&p==6&&on==1);return 0;
}
'''
code += part('enum {\n\tPHOEBUS_PS_DOWN','/* Decode the PHY')
code += part('static int32 phoebus_wan_apply(', '/* SDS0 is the WAN.')
code += part('#define WAN_SDS_IRQ_ENABLE','/* The SDK and GMAC register')
code += r'''
static void drain(void) {
 assert(pending);pending=0;wan_sds_work(NULL);assert(!pending&&!wan_sds_lock);
}
static void fire(int bits) { latch|=bits; in_irq=1;handler();in_irq=0; }
int main(void) {
 assert(!strcmp(phoebus_ps_str[PHOEBUS_PS_100F],"100F"));
 rtl9607c_wan_link_open();assert(!handler&&!pending);
 wan_sds_ready=true;
 /* Startup after an already-negotiated cable. No IRQ is required. */
 status=0xa02b8;word=0xd401;latch=0x82;
 rtl9607c_wan_link_open();
 assert(handler&&installs==1&&masks==1&&latch==0x6082);
 drain();assert(mac.linkStatus&&mac.speed==1&&mac.duplex);
 fire(0);assert(!pending&&clears==1&&latch==0x6082);
 /* Both events latched on both edges. Never infer link from IRQ direction. */
 latch=0x6000;status=0xa0010;word=0x4001;fire(5);
 assert(latch==0x6000&&mac.linkStatus);drain();assert(!mac.linkStatus);
 status=0xa02b0;word=0xd401;fire(5);
 assert(latch==0x6000&&!mac.linkStatus);drain();assert(mac.linkStatus&&mac.speed==1);
 for (unsigned speed=0;speed<3;speed++) for (unsigned full=0;full<2;full++) {
  word=0xc001|(speed<<10)|(full<<12);fire(4);fire(1);drain();
  assert(mac.linkStatus&&mac.speed==(int)speed&&mac.duplex==(int)full);
 }
 status=0;fire(4);drain();assert(!mac.linkStatus);
 status=0xa02b8;word=0xffff;fire(1);drain();assert(attempts==1&&!mac.linkStatus);
 word=0xfc01;fire(1);drain();assert(attempts==2&&!mac.linkStatus);
 word=0xd401;fail_ack=1;fire(5);assert(!(latch&0x6000)&&!pending);
 fail_ack=0;rtl9607c_wan_link_open();assert(installs==1&&masks==2);
 drain();assert(mac.linkStatus&&mac.speed==1);
 puts("PASS measured link words and latches, initial carrier, reconnect, debounce, speed and duplex, invalid words, W1C isolation, IRQ failure and rearm");
}
'''
with tempfile.TemporaryDirectory() as tmp:
    exe = Path(tmp)/'wan-serdes'
    subprocess.run(['cc','-std=c11','-O2','-Wall','-Werror','-fsanitize=undefined','-x','c','-','-o',exe],input=code,text=True,check=True)
    subprocess.run([exe],check=True)
