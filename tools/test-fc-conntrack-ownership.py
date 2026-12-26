#!/usr/bin/env python3
"""Exercise actual FC hooks/selection and skb ownership code without a router.
The normal run covers the BSP overlay and shared SDK, IPv4/IPv6 registration,
modern and legacy helper APIs, and refcounts through bridge/tunnel lifetimes.
"""
from pathlib import Path
import os
import argparse,subprocess,tempfile
bsp=Path(__file__).resolve().parents[1]
p=argparse.ArgumentParser(description=__doc__)
p.add_argument('--fc-root',type=Path,help='test another source tree (for negative controls)')
a=p.parse_args()

def body(text,name):
 start=text.index('{',text.index(name+'('));depth=0
 for end in range(start,len(text)):
  if text[end]=='{':depth+=1
  elif text[end]=='}':
   depth-=1
   if not depth:return text[start:end+1]
 raise ValueError(name)

skb=(bsp/'overlay/net/core/skbuff.c').read_text()
copy=skb.index('if (new->fcIngressData.ct)',skb.index('static void __copy_skb_header'))
copy=skb[copy:skb.index('#endif',copy)]
release=skb.index('if (skb->fcIngressData.ct)',skb.index('void skb_release_head_state'))
release=skb[release:skb.index('#endif',release)]
fallback=skb.index('if (skb->fcIngressData.ct)',skb.index('static void kfree_skbmem'))
fallback=skb[fallback:skb.index('#endif',fallback)]
scrub_start=skb.index('void skb_scrub_packet(')
scrub=skb.index('#if defined(CONFIG_RTK_L34_FLEETCONNTRACK_ENABLE)',scrub_start)
scrub=skb[scrub+len('#if defined(CONFIG_RTK_L34_FLEETCONNTRACK_ENABLE)'):skb.index('#endif',scrub)]
assert skb.index('if (!xnet)',scrub_start)<skb.index('Cloned skbs own separate private pins',scrub_start)
core=(bsp/'overlay/drivers/net/ethernet/realtek/rtl86900/FleetConntrackDriver/core/rtk_fc_internal.c').read_text()
roots=[a.fc_root] if a.fc_root else [bsp/'overlay/drivers/net/ethernet/realtek/rtl86900/FleetConntrackDriver',bsp/'sdk/vendor/realtek-net/rtl86900/FleetConntrackDriver']
prefix=r'''
#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#define KERNEL_VERSION(a,b,c) (((a)<<16)|((b)<<8)|(c))
#define NF_ACCEPT 1
#define SUCCESS 0
#define FAIL -1
#define FALSE false
#define TRUE true
#define RTK_FC_RET_OK 0
#define RTK_FC_RET_LRN_FAIL -2
#define FCMGR_PRK(...) ((void)0)
struct refs {unsigned n;};
struct nf_conntrack {struct refs use;};
struct nf_conn {
 struct nf_conntrack ct_general;
 bool confirmed,dying,destroyed;
 unsigned frees;
#if LINUX_VERSION_CODE < KERNEL_VERSION(4,14,0)
 struct {unsigned long data;} timeout;
#endif
};
struct ingress {struct nf_conn *ct;bool doLearning,isDualHeader;};
struct sk_buff {struct nf_conn *normal;struct ingress fcIngressData;unsigned stat_ip;};
struct nf_hook_state {void *in;};
enum ip_conntrack_info {IP_CT_NEW};
static unsigned refcount_read(struct refs *r){return r->n;}
#define atomic_read refcount_read
static bool nf_ct_is_confirmed(struct nf_conn *ct){assert(!ct->destroyed);return ct->confirmed;}
static bool nf_ct_is_dying(struct nf_conn *ct){assert(!ct->destroyed);return ct->dying;}
static void nf_conntrack_get(struct nf_conntrack *ct){assert(ct->use.n>0);ct->use.n++;}
static void nf_conntrack_put(struct nf_conntrack *ct){assert(ct->use.n>0);if(!--ct->use.n){struct nf_conn *c=(void*)ct;assert(!c->destroyed);c->destroyed=true;c->frees++;}}
static struct nf_conn *nf_ct_get(struct sk_buff *skb,enum ip_conntrack_info *info){*info=IP_CT_NEW;assert(!skb->normal || !skb->normal->destroyed);return skb->normal;}
static void devStackto_skb_fcIngressData(struct sk_buff *skb,void *dev,int x){(void)skb;(void)dev;(void)x;}
static void init_ct(struct nf_conn *ct,unsigned n,bool confirmed){
 memset(ct,0,sizeof(*ct));ct->ct_general.use.n=n;ct->confirmed=confirmed;
#if LINUX_VERSION_CODE < KERNEL_VERSION(4,14,0)
 ct->timeout.data=(unsigned long)ct;
#endif
}
static unsigned int prerouting(void *priv,struct sk_buff *skb,const struct nf_hook_state *state)
'''
functions=r'''
struct rt_skbuff {struct sk_buff *skb;};
struct rt_nfconn {struct nf_conn *ct;};
struct packet {bool dualHdrType;};
typedef struct packet rtk_fc_pktHdr_t;
typedef struct ingress rtk_fc_ingress_data_t;
typedef int rtk_fc_ret_t;
struct {struct {bool flow_skipAllPsTracking;} controlFuc;} fc_db;
#define RTSKB_FCIGRDATA(s) (&(s)->skb->fcIngressData)
#define RTSKB_SKB(s) ((s)->skb)
#define RTK_FC_HOOK_PS_CT_GET(s,p) rtk_fc_ct_get((s),(p))
#define RTK_FC_HOOK_PS_CT_SESSION_ALIVE_CHECK(c,a) do {if(rtk_fc_ct_session_alive_check((c),(a))) *(a)=false;}while(0)
#define RTK_FC_HOOK_CONVERTER_CT(c,r) ((r)->ct=(c))
static rtk_fc_ret_t decision(struct rt_skbuff *rtskb,rtk_fc_pktHdr_t *pPktHdr,struct rt_nfconn **rtct)
'''
tests=r'''
static void normal_drop(struct sk_buff *s){if(s->normal){nf_conntrack_put(&s->normal->ct_general);s->normal=NULL;}}
static void drop(struct sk_buff *s){release_fc(s);normal_drop(s);fallback_fc(s);}
static void clone_skb(struct sk_buff *new,struct sk_buff *old){*new=*old;if(new->normal)nf_conntrack_get(&new->normal->ct_general);copy_fc(new);}
static bool eligible(struct sk_buff *s,bool dual,struct nf_conn **chosen){
 struct rt_skbuff r={s};struct packet p={dual};struct rt_nfconn result={0},*out=&result;
 *chosen=NULL;
 if(!s->fcIngressData.doLearning)return false;
 if(decision(&r,&p,&out))return false;
 *chosen=out->ct;return true;
}
int main(void){
 unsigned checks=0;
 for(unsigned family=4;family<=6;family+=2){
  struct nf_conn a,b;struct nf_conn *chosen;struct sk_buff s,clone;struct nf_hook_state state={0};
  /* New tracked packet keeps netfilter's exclusive unconfirmed ownership. */
  init_ct(&a,1,false);s=(struct sk_buff){.normal=&a,.fcIngressData.doLearning=true};assert(!nf_ct_is_confirmed(&a));
  assert(prerouting(NULL,&s,&state)==NF_ACCEPT);assert(a.ct_general.use.n==1 && !s.fcIngressData.ct && !s.fcIngressData.doLearning);assert(s.normal==&a);
  clone_skb(&clone,&s);drop(&clone);assert(a.ct_general.use.n==1);assert(!eligible(&s,false,&chosen));
  /* Netfilter may confirm normally; this packet remains deferred. */
  a.confirmed=true;nf_conntrack_get(&a.ct_general);assert(!eligible(&s,false,&chosen));drop(&s);assert(a.ct_general.use.n==1);nf_conntrack_put(&a.ct_general);assert(a.frees==1);checks++;
  /* Free-shell fallback releases its own metadata-only pin exactly once. */
  init_ct(&a,1,true);s=(struct sk_buff){.fcIngressData.ct=&a};fallback_fc(&s);fallback_fc(&s);assert(a.frees==1 && !s.fcIngressData.ct);checks++;
  /* Later confirmed packet remains eligible for ordinary NAT/HW learning. */
  init_ct(&a,2,true);s=(struct sk_buff){.normal=&a,.fcIngressData.doLearning=true};
  assert(prerouting(NULL,&s,&state)==NF_ACCEPT);assert(a.ct_general.use.n==3 && s.fcIngressData.ct==&a);
  assert(eligible(&s,false,&chosen) && chosen==&a);assert(prerouting(NULL,&s,&state)==NF_ACCEPT && a.ct_general.use.n==3);
  clone_skb(&clone,&s);assert(a.ct_general.use.n==5);drop(&clone);assert(a.ct_general.use.n==3);drop(&s);assert(a.ct_general.use.n==1);nf_conntrack_put(&a.ct_general);assert(a.frees==1);checks++;
  /* Confirmed PPPoE/tunnel fallback remains owned after normal nfct reset. */
  init_ct(&a,2,true);s=(struct sk_buff){.normal=&a,.fcIngressData.doLearning=true};prerouting(NULL,&s,&state);normal_drop(&s);
  assert(eligible(&s,false,&chosen) && chosen==&a);clone_skb(&clone,&s);assert(a.ct_general.use.n==3);drop(&s);drop(&clone);assert(a.ct_general.use.n==1);nf_conntrack_put(&a.ct_general);assert(a.frees==1);checks++;
  /* First PPPoE packet must not become an untracked offload after reset. */
  init_ct(&a,1,false);s=(struct sk_buff){.normal=&a,.fcIngressData.doLearning=true};prerouting(NULL,&s,&state);a.confirmed=true;nf_conntrack_get(&a.ct_general);normal_drop(&s);
  assert(!eligible(&s,false,&chosen) && !s.fcIngressData.ct);drop(&s);nf_conntrack_put(&a.ct_general);assert(a.frees==1);checks++;
  /* Confirmation clash replaces the object; no stale private ref survives. */
  init_ct(&a,1,false);init_ct(&b,1,true);s=(struct sk_buff){.normal=&a,.fcIngressData.doLearning=true};prerouting(NULL,&s,&state);normal_drop(&s);assert(a.frees==1);
  nf_conntrack_get(&b.ct_general);s.normal=&b;assert(!eligible(&s,false,&chosen));drop(&s);assert(b.ct_general.use.n==1);nf_conntrack_put(&b.ct_general);checks++;
  /* Retire inherited unconfirmed pins even when learning was disabled. */
  for(unsigned learn=0;learn<2;learn++){
   init_ct(&a,2,false);s=(struct sk_buff){.normal=&a,.fcIngressData={.ct=&a,.doLearning=learn}};prerouting(NULL,&s,&state);
   assert(a.ct_general.use.n==1 && s.normal==&a && !s.fcIngressData.ct && !s.fcIngressData.doLearning);drop(&s);assert(a.frees==1);checks++;
  }
  /* Retire an invalid inner cache without damaging a different outer ct. */
  init_ct(&a,1,false);init_ct(&b,1,false);s=(struct sk_buff){.normal=&b,.fcIngressData={.ct=&a,.doLearning=true}};prerouting(NULL,&s,&state);
  assert(a.frees==1 && b.ct_general.use.n==1 && !s.fcIngressData.doLearning && !s.fcIngressData.ct);drop(&s);assert(b.frees==1);checks++;
  /* WireGuard scrub clears the private identity and releases only this
   * clone's pin. Repeated scrub/free must not leak or double-put it. */
  init_ct(&a,2,true);s=(struct sk_buff){.normal=&a,.fcIngressData.doLearning=true,.stat_ip=123};prerouting(NULL,&s,&state);
  clone_skb(&clone,&s);normal_drop(&clone);scrub_fc(&clone);scrub_fc(&clone);
  assert(!clone.fcIngressData.ct && !clone.fcIngressData.doLearning && !clone.stat_ip);
  assert(a.ct_general.use.n==3 && s.fcIngressData.ct==&a && s.fcIngressData.doLearning);
  drop(&clone);normal_drop(&s);scrub_fc(&s);drop(&s);assert(a.ct_general.use.n==1);nf_conntrack_put(&a.ct_general);assert(a.frees==1);checks++;
  /* A transformed skb may have different inner and outer references. */
  init_ct(&a,1,true);init_ct(&b,1,true);s=(struct sk_buff){.normal=&b,.fcIngressData={.ct=&a,.doLearning=true}};
  normal_drop(&s);scrub_fc(&s);drop(&s);assert(a.frees==1 && b.frees==1 && !s.fcIngressData.doLearning);checks++;
  /* Preserve inner/outer confirmed selection rules. */
  init_ct(&a,1,true);init_ct(&b,1,true);s=(struct sk_buff){.normal=&b,.fcIngressData={.ct=&a,.doLearning=true}};
  assert(!eligible(&s,false,&chosen) && !s.fcIngressData.doLearning);s.fcIngressData.doLearning=true;assert(eligible(&s,true,&chosen) && chosen==&a);drop(&s);assert(a.frees==1 && b.frees==1);checks++;
  /* Other learning entry points reject a still-unconfirmed object. */
  init_ct(&a,1,false);s=(struct sk_buff){.normal=&a,.fcIngressData.doLearning=true};assert(!eligible(&s,false,&chosen));drop(&s);assert(a.frees==1);checks++;
  /* A dying cache is released, never resurrected or used to learn a flow. */
  init_ct(&a,2,true);s=(struct sk_buff){.normal=&a,.fcIngressData.doLearning=true};prerouting(NULL,&s,&state);a.dying=true;
  assert(!eligible(&s,false,&chosen));prerouting(NULL,&s,&state);assert(!s.fcIngressData.ct && !s.fcIngressData.doLearning && a.ct_general.use.n==2);drop(&s);nf_conntrack_put(&a.ct_general);assert(a.frees==1);checks++;
  /* Stateless L2 and explicit skip-tracking support are retained. */
  s=(struct sk_buff){.fcIngressData.doLearning=true};prerouting(NULL,&s,&state);assert(eligible(&s,false,&chosen) && !chosen);drop(&s);
  init_ct(&a,2,true);s=(struct sk_buff){.normal=&a,.fcIngressData.doLearning=true};prerouting(NULL,&s,&state);fc_db.controlFuc.flow_skipAllPsTracking=true;assert(eligible(&s,false,&chosen)&&!chosen);fc_db.controlFuc.flow_skipAllPsTracking=false;drop(&s);nf_conntrack_put(&a.ct_general);checks++;
 }
 printf("PASS %u ownership/learning cases: new IPv4/IPv6, confirmed NAT, clones/free, PPPoE/tunnels, clash, stale/dying refs, stateless L2 and tracking policy\n",checks);
}
'''
for root in roots:
 helper=(root/'src/rtk_fc_helper.c').read_text();ps=(root/'src/rtk_fc_helper_ps.c').read_text()
 assert '.pf\t\t\t= NFPROTO_IPV4' in helper and '.pf\t\t\t= NFPROTO_IPV6' in helper
 for version in ('KERNEL_VERSION(7,4,0)','KERNEL_VERSION(4,4,0)'):
  source='#define LINUX_VERSION_CODE '+version+'\n'+prefix+body(helper,'fc_nf_prerouting_cache')+'\n'
  source+='static int rtk_fc_ct_get(struct sk_buff *skb,struct nf_conn **ct)\n'+body(ps,'rtk_fc_ct_get')+'\n'
  source+='static int rtk_fc_ct_session_alive_check(struct nf_conn *ct,bool *alive)\n'+body(ps,'rtk_fc_ct_session_alive_check')+'\n'
  source+=functions+body((root/'core/rtk_fc_internal.c').read_text(),'rtk_fc_flow_ct_decision')+'\nstatic void copy_fc(struct sk_buff *new){\n'+copy+'}\nstatic void release_fc(struct sk_buff *skb){\n'+release+'}\nstatic void fallback_fc(struct sk_buff *skb){\n'+fallback+'}\nstatic void scrub_fc(struct sk_buff *skb){\n'+scrub+'}\n'+tests
  with tempfile.TemporaryDirectory() as d:
   f=Path(d)/'test.c';f.write_text(source);exe=Path(d)/'test'
   subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-Wno-unused-parameter','-g','-fsanitize=address,undefined','-fno-omit-frame-pointer',str(f),'-o',str(exe)],check=True)
   subprocess.run([str(exe)],check=True)
  print('  source:',root.relative_to(bsp) if root.is_relative_to(bsp) else root.name,version)
# Keep the upstream bridge guard and existing egress deferral gate intact.
bridge=(Path(os.environ.get('BSP_TEST_KERNEL', bsp/'build/linux-7.4'))/'net/bridge/br_netfilter_hooks.c').read_text() if (Path(os.environ.get('BSP_TEST_KERNEL', bsp/'build/linux-7.4'))/'net/bridge/br_netfilter_hooks.c').exists() else ''
if bridge:assert 'WARN_ON_ONCE(refcount_read(&nfct->use) != 1)' in bridge
driver=(bsp/'sdk/vendor/realtek-net/rtl86900/FleetConntrackDriver/core/rtk_fc_driver.c').read_text()
gate=driver[driver.index('if(!RTSKB_FCIGRDATA(handle_rtskb)->doLearning)'):]
assert 'goto EGRESS_TX;' in gate[:250] and 'DROP' not in gate[:250]
print('PASS source gates: both IP families retained; deferred packet still transmitted; bridge ownership warning not suppressed')
