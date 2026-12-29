#!/usr/bin/env python3
"""Run the auth timeout claim and association promotion against a mock peer."""
from pathlib import Path
import subprocess as sp
import tempfile
import os

root = Path(__file__).resolve().parents[1]
ap = (root/'sdk/vendor/realtek-wireless/g6_wifi_driver/core/rtw_ap.c').read_text()
mlme = (root/'overlay/drivers/net/wireless/realtek/g6_wifi_driver/core/rtw_mlme_ext.c').read_text()
i = ap.index('static bool rtw_auth_timeout_claim(')
claim = ap[i:ap.index('\n}',i)+2]
flow = ap[ap.index('void expire_timeout_chk('):]
assert flow.index('rtw_auth_timeout_claim(pstapriv, psta)') < flow.index('ap_free_sta(')
i = mlme.index('/* Pair with the timeout worker.')
promote = mlme[i:mlme.index('_rtw_spinlock_bh(&pstapriv->asoc_list_lock)',i)]
code = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#define WIFI_DELETE_STATE 0x1000
#define WIFI_FW_ASSOC_SUCCESS 0x4000
#define WIFI_FW_ASSOC_STATE 0x2000
#define _FAIL 0
struct sta_priv { int auth_list_lock,auth_list_cnt,expire_to,padapter; };
struct sta_info { int auth_list,asoc_list,padapter,phl_sta,state,expire_to,sae_status; };
static void _rtw_spinlock_bh(int *l){assert(!*l);*l=1;}
static void _rtw_spinunlock_bh(int *l){assert(*l);*l=0;}
static int rtw_is_list_empty(int *l){return !*l;}
static void rtw_list_delete(int *l){assert(*l);*l=0;}
''' + claim + '''
static int associate(struct sta_priv *pstapriv,struct sta_info *pstat){
''' + promote + '''
 return 1;
}
int main(void){
 struct sta_priv p={.auth_list_cnt=1,.expire_to=90,.padapter=1};
 struct sta_info s={.auth_list=1,.padapter=1,.phl_sta=1};
 assert(associate(&p,&s));
 assert(!rtw_auth_timeout_claim(&p,&s));
 assert(!p.auth_list_cnt && !s.auth_list && s.expire_to==90);
 s.auth_list=1;p.auth_list_cnt=1;s.expire_to=0;
 assert(!rtw_auth_timeout_claim(&p,&s));
 assert(!p.auth_list_cnt && s.expire_to==90);
 s.state=0;s.auth_list=1;p.auth_list_cnt=1;s.expire_to=2;
 assert(!rtw_auth_timeout_claim(&p,&s));
 s.expire_to=0;s.padapter=2;
 assert(!rtw_auth_timeout_claim(&p,&s));
 s.padapter=1;
 assert(rtw_auth_timeout_claim(&p,&s));
 assert(!associate(&p,&s));
 assert(!rtw_auth_timeout_claim(&p,&s));
 assert(!p.auth_list_cnt && !p.auth_list_lock);
 s.state=0;s.auth_list=1;p.auth_list_cnt=1;s.sae_status=1;s.expire_to=40;
 assert(rtw_auth_timeout_claim(&p,&s));
 puts("PASS cached association, stale expiry, reauth, adapter identity, expiry-first, SAE failure");
}
'''
with tempfile.TemporaryDirectory() as d:
    exe = Path(d)/'test'
    cc = os.environ.get('WIFI_TEST_CC','cc')
    flags = ['-fsanitize=address,undefined'] if cc=='cc' else ['-static']
    sp.run([cc,'-std=c11','-Wall','-Werror',*flags,'-x','c','-','-o',exe],input=code,text=True,check=True)
    sp.run(([os.environ['QEMU_MIPS']] if cc!='cc' else [])+[exe],check=True)
