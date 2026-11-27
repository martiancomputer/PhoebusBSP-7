#!/usr/bin/env python3
"""Compile and exercise the real 7.4 key shims without router hardware."""
from pathlib import Path
import re
import subprocess
import tempfile

root=Path(__file__).resolve().parents[1]
for driver,prefix,legacy in [('g6_wifi_driver/os_dep/linux/ioctl_cfg80211.c','ph_','cfg80211_rtw_'),('rtl8192cd/8192cd_cfg80211.c','rtk_shim_','realtek_cfg80211_')]:
    source=(root/'overlay/drivers/net/wireless/realtek'/driver).read_text()
    shims=[]
    for operation in ('add_key','get_key','del_key'):
        match=re.search(r'static int '+prefix+operation+r'\([^\{]+\{[^}]+\}',source)
        assert match,operation
        shims.append(match[0])
    header='''#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <errno.h>
typedef uint8_t u8;
struct wiphy {int unused;};
struct net_device {int unused;};
struct wireless_dev {struct net_device *netdev;};
struct key_params {int unused;};
enum nl80211_key_type {NL80211_KEYTYPE_GROUP,NL80211_KEYTYPE_PAIRWISE,NL80211_KEYTYPE_PEERKEY,NL80211_KEYTYPE_CIGTK};
static int calls;static bool observed;
'''
    fake=f'''
static int {legacy}add_key(struct wiphy*w,struct net_device*n,u8 index,bool pairwise,const u8*mac,struct key_params*p){{calls++;observed=pairwise;return 17;}}
static int {legacy}get_key(struct wiphy*w,struct net_device*n,u8 index,bool pairwise,const u8*mac,void*cookie,void(*cb)(void*,struct key_params*)){{calls++;observed=pairwise;return 17;}}
static int {legacy}del_key(struct wiphy*w,struct net_device*n,u8 index,bool pairwise,const u8*mac){{calls++;observed=pairwise;return 17;}}
'''
    body=f'''int main(void){{struct wiphy w;struct net_device n;struct wireless_dev d={{&n}};struct key_params params;
for(int type=0;type<5;type++){{
int before=calls;
int a={prefix}add_key(&w,&d,0,1,type,NULL,&params);
int b={prefix}get_key(&w,&d,0,1,type,NULL,NULL,NULL);
int c={prefix}del_key(&w,&d,0,1,type,NULL);
if(type<2){{assert(a==17&&b==17&&c==17&&calls==before+3);assert(observed==(type==1));}}
else assert(a==-EOPNOTSUPP&&b==-EOPNOTSUPP&&c==-EOPNOTSUPP&&calls==before);
}}return 0;}}
'''
    with tempfile.TemporaryDirectory(prefix='keytype-shims-') as directory:
        file=Path(directory)/'test.c';binary=Path(directory)/'test'
        file.write_text(header+fake+'\n'.join(shims)+body)
        subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-Wno-unused-parameter','-fsanitize=address,undefined',str(file),'-o',str(binary)],check=True)
        subprocess.run([str(binary)],check=True)
print('PASS both Linux 7.4 key adapters preserve group/pairwise semantics and reject unsupported types')
