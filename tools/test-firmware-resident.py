#!/usr/bin/env python3
"""Exercise actual BSP firmware validation with no kernel/device side effects."""
from pathlib import Path
import subprocess,tempfile
b=Path(__file__).resolve().parents[1]
s=(b/'sdk/vendor/realtek-wireless/g6_wifi_driver/phl/hal_g6/rtl8192xb/rtl8192xb_halinit.c').read_text()
f=s[s.index('static int bsp_ap_firmware_8192xb('):s.index('\n#endif',s.index('    return 0;\n}',s.index('static int bsp_ap_firmware_8192xb('))) ]
with tempfile.TemporaryDirectory() as d:
 p=Path(d);src=p/'test.c';exe=p/'test'
 src.write_text('''#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <errno.h>
typedef uint8_t u8;typedef uint32_t u32;
#define MAC_FW_8192XB_U1 1
#define MAC_FW_8192XB_U2 1
#define MAC_FW_CATEGORY_AP 1
#define RTW_MAX_FW_SIZE 0x100000
#define CAV 0
#define CBV 1
#define KERN_INFO ""
#define printk(...) ((void)0)
struct hal_com {int cv;}; struct hal_info_t {struct hal_com *hal_com;};
struct firmware {size_t size;const u8 *data;};
static u8 array_8192xb_u1_ap[]={1,2,3},array_8192xb_u2_ap[]={4,5,6};
static int atomic_context,irq_disabled,fetch_error,releases;static struct firmware supplied;
static int in_atomic(void){return atomic_context;}static int irqs_disabled(void){return irq_disabled;}
static int request_firmware_direct(const struct firmware **out,const char *name,void *device){(void)name;(void)device;if(fetch_error)return fetch_error;*out=&supplied;return 0;}
static void release_firmware(const struct firmware *fw){assert(fw==&supplied);releases++;}
'''+f+'''int main(void){struct hal_com com={.cv=CAV};struct hal_info_t hal={.hal_com=&com};
 supplied=(struct firmware){sizeof(array_8192xb_u1_ap),array_8192xb_u1_ap};assert(!bsp_ap_firmware_8192xb(&hal));assert(releases==1);
 com.cv=CBV;supplied.data=array_8192xb_u2_ap;assert(!bsp_ap_firmware_8192xb(&hal));assert(releases==2);
 supplied.data=array_8192xb_u1_ap;assert(bsp_ap_firmware_8192xb(&hal)==-EINVAL);assert(releases==3);
 supplied.size=2;assert(bsp_ap_firmware_8192xb(&hal)==-EINVAL);assert(releases==4);
 fetch_error=-ENOENT;assert(bsp_ap_firmware_8192xb(&hal)==1);fetch_error=-EIO;assert(bsp_ap_firmware_8192xb(&hal)==-EIO);
 fetch_error=0;atomic_context=1;assert(bsp_ap_firmware_8192xb(&hal)==1);atomic_context=0;irq_disabled=1;assert(bsp_ap_firmware_8192xb(&hal)==1);irq_disabled=0;com.cv=99;assert(bsp_ap_firmware_8192xb(&hal)==1);
 return 0;}
''')
 subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-fsanitize=address,undefined',str(src),'-o',str(exe)],check=True);subprocess.run([str(exe)],check=True)
print('PASS actual firmware gate: U1/U2 exact validation, corrupt/short/read errors rejected, missing/atomic recovery retained, no extra firmware allocation')
