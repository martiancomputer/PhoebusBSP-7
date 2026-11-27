#!/usr/bin/env python3
"""Exercise the actual G6 DEL_KEY callback against a synchronous mock HAL."""
from pathlib import Path
import subprocess
import tempfile
import sys

bsp = Path(__file__).resolve().parents[1]
source = Path(sys.argv[1]) if len(sys.argv) > 1 else bsp / 'overlay/drivers/net/wireless/realtek/g6_wifi_driver/os_dep/linux/ioctl_cfg80211.c'
text = source.read_text()
begin = text.index('static int cfg80211_rtw_del_key(')
end = text.index('static int cfg80211_rtw_set_default_key(', begin)
callback = text[begin:end]
shim = r'''
#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
typedef uint8_t u8;
#define KERNEL_VERSION(a,b,c) (((a)<<16)|((b)<<8)|(c))
#define LINUX_VERSION_CODE KERNEL_VERSION(7,3,0)
#define BIT(n) (1U<<(n))
#define _TRUE 1
#define _FALSE 0
#define _NO_PRIVACY_ 0
#define PHL_CMD_DIRECTLY 0
#define RTW_INFO(...) ((void)0)
struct sta_info {
 void *phl_sta;
 u8 key_installed[3];
 int ieee8021x_blocked,bpairwise_key_installed,dot118021XPrivacy;
 unsigned char dot118021x_UncstKey[32],dot11tkiptxmickey[16],dot11tkiprxmickey[16];
 struct {uint64_t val;} dot11txpn,dot11rxpn;
};
struct security_priv {int dot11PrivacyKeyIndex,bWepDefaultKeyIdxSet;};
struct sta_priv {struct sta_info *sta;};
typedef struct {struct security_priv securitypriv;struct sta_priv stapriv;} _adapter;
struct net_device {_adapter *adapter;}; struct wiphy {int unused;};
static void *rtw_netdev_priv(struct net_device *n){return n->adapter;}
static int is_multicast_ether_addr(const u8 *m){return m[0]&1;}
static struct sta_info *rtw_get_stainfo(struct sta_priv *s,const u8 *m){(void)m;return s->sta;}
static void memzero_explicit(void *v,unsigned long n){volatile u8 *p=v;while(n--)*p++=0;}
static int calls,fail;
static int rtw_hw_del_key(_adapter *a,struct sta_info *s,u8 index,u8 type,int mode,unsigned timeout){
 assert(s==a->stapriv.sta); assert(type==0); assert(mode==PHL_CMD_DIRECTLY); assert(timeout==0);
 calls++; if(fail)return -1; s->key_installed[type]&=~BIT(index);return 0;
}
'''
checks = r'''
static void reset(struct sta_info *s){
 memset(s,0,sizeof(*s));s->phl_sta=s;s->key_installed[0]=1;
 s->bpairwise_key_installed=1;s->dot118021XPrivacy=4;
 memset(s->dot118021x_UncstKey,0x5a,sizeof(s->dot118021x_UncstKey));
 memset(s->dot11tkiptxmickey,0x5a,sizeof(s->dot11tkiptxmickey));
 memset(s->dot11tkiprxmickey,0x5a,sizeof(s->dot11tkiprxmickey));
 s->dot11txpn.val=123;s->dot11rxpn.val=456;calls=fail=0;
}
int main(void){
 struct sta_info s;_adapter a={.stapriv={&s}};struct net_device n={&a};u8 mac[6]={2};
 reset(&s);
 assert(cfg80211_rtw_del_key(0,&n,0,true,mac)==0);
 assert(calls==1 && !s.key_installed[0] && !s.bpairwise_key_installed);
 assert(s.ieee8021x_blocked && !s.dot118021XPrivacy);
 for(unsigned i=0;i<sizeof(s.dot118021x_UncstKey);i++)assert(!s.dot118021x_UncstKey[i]);
 for(unsigned i=0;i<sizeof(s.dot11tkiptxmickey);i++)assert(!s.dot11tkiptxmickey[i] && !s.dot11tkiprxmickey[i]);
 assert(!s.dot11txpn.val && !s.dot11rxpn.val);
 assert(cfg80211_rtw_del_key(0,&n,0,true,mac)==0 && calls==1);
 reset(&s);fail=1;
 assert(cfg80211_rtw_del_key(0,&n,0,true,mac)==-EIO);
 assert(s.ieee8021x_blocked && s.key_installed[0]==1 && s.bpairwise_key_installed);
 assert(s.dot118021x_UncstKey[0]==0x5a && s.dot11rxpn.val==456);
 fail=0;assert(cfg80211_rtw_del_key(0,&n,0,true,mac)==0 && calls==2);
 reset(&s);s.key_installed[0]=3;
 assert(cfg80211_rtw_del_key(0,&n,0,true,mac)==0 && s.key_installed[0]==2);
 assert(s.bpairwise_key_installed && !s.ieee8021x_blocked && s.dot118021x_UncstKey[0]==0x5a);
 reset(&s);assert(cfg80211_rtw_del_key(0,&n,4,true,mac)==-EINVAL && !calls);
 assert(cfg80211_rtw_del_key(0,&n,0,true,0)==-EINVAL && !calls);
 mac[0]=1;assert(cfg80211_rtw_del_key(0,&n,0,true,mac)==-EINVAL && !calls);mac[0]=2;
 s.phl_sta=0;assert(cfg80211_rtw_del_key(0,&n,0,true,mac)==-ENOENT && !calls);
 a.stapriv.sta=0;assert(cfg80211_rtw_del_key(0,&n,0,true,mac)==0 && !calls);
 a.stapriv.sta=&s;reset(&s);
 assert(cfg80211_rtw_del_key(0,&n,0,false,0)==0 && !calls && s.bpairwise_key_installed);
 return 0;
}
'''
with tempfile.TemporaryDirectory(prefix='key-delete-') as tmp:
    c = Path(tmp) / 'check.c'; binary = Path(tmp) / 'check'
    c.write_text(shim + callback + checks)
    subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter', '-Wno-unused-function',
                    '-fsanitize=address,undefined', '-fno-omit-frame-pointer', str(c), '-o', str(binary)], check=True)
    subprocess.run([str(binary)], check=True)
print('PASS: synchronous PTK deletion, retry on HAL failure, zeroization, idempotence, peer/key isolation, invalid input')
