#!/usr/bin/env python3
"""Compile the production shortcut tuple guard against NAT/tunnel fixtures."""
from pathlib import Path
import subprocess,tempfile
root=Path(__file__).resolve().parents[1]
def body(text,name):
 start=text.index('{',text.index(name+'('));depth=0
 for end in range(start,len(text)):
  if text[end]=='{':depth+=1
  elif text[end]=='}':
   depth-=1
   if not depth:return text[start:end+1]
 raise ValueError(name)
prefix=r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <netinet/in.h>
typedef uint8_t uint8;typedef uint16_t uint16;typedef uint32_t uint32;
enum {IP_CT_DIR_MAX=2};
union address {uint32 ip;struct in6_addr in6;};
struct nf_conntrack_tuple {
 struct {union address u3;struct {uint16 all;} u;int l3num;} src;
 struct {union address u3;struct {uint16 all;} u;int protonum;} dst;
};
struct nf_conn {struct {struct nf_conntrack_tuple tuple;} tuplehash[2];};
struct ip {uint32 saddr,daddr;};struct ip6 {struct in6_addr saddr,daddr;};
struct ports {uint16 source,dest;};
typedef struct {struct ip *iph;struct ip6 *ip6h;struct ports *tcph,*udph;} rtk_fc_pktHdr_t;
static bool match(struct nf_conn *ct,rtk_fc_pktHdr_t *packet)
'''
tests=r'''
int main(void){
 unsigned checks=0;
 for(int family=0;family<2;family++)for(int udp=0;udp<2;udp++)for(int dir=0;dir<2;dir++){
  struct nf_conn ct={0};
  struct nf_conntrack_tuple *tuple=&ct.tuplehash[dir].tuple;
  tuple->src.l3num=family?AF_INET6:AF_INET;
  tuple->dst.protonum=udp?IPPROTO_UDP:IPPROTO_TCP;
  struct ip ip={htonl(0xc6120064),htonl(0xcb007101)};struct ip6 ip6={.saddr={.s6_addr={0x20,1,0xdb,0x8,0,0,0,0,0,0,0,0,0,0,0,1}},.daddr={.s6_addr={0x20,1,0xdb,0x8,0,0,0,0,0,0,0,0,0,0,0,2}}};
  struct ports ports={htons(12345),htons(443)};
  rtk_fc_pktHdr_t p={.iph=family?NULL:&ip,.ip6h=family?&ip6:NULL,.tcph=udp?NULL:&ports,.udph=udp?&ports:NULL};

  if(family){tuple->src.u3.in6=ip6.saddr;tuple->dst.u3.in6=ip6.daddr;}else{tuple->src.u3.ip=ip.saddr;tuple->dst.u3.ip=ip.daddr;}
  tuple->src.u.all=ports.source;tuple->dst.u.all=ports.dest;
  assert(match(&ct,&p));checks++; /* includes original/reply NAT ingress */
  ports.source^=htons(1);assert(!match(&ct,&p));ports.source^=htons(1);checks++;
  ports.dest^=htons(1);assert(!match(&ct,&p));ports.dest^=htons(1);checks++;
  if(family)ip6.saddr.s6_addr[15]^=1;else ip.saddr^=htonl(1);
  assert(!match(&ct,&p));checks++;
  if(family)ip6.saddr.s6_addr[15]^=1;else ip.saddr^=htonl(1);
  if(family)ip6.daddr.s6_addr[15]^=1;else ip.daddr^=htonl(1);
  assert(!match(&ct,&p));checks++;
  if(family)ip6.daddr.s6_addr[15]^=1;else ip.daddr^=htonl(1);
  tuple->dst.protonum=udp?IPPROTO_TCP:IPPROTO_UDP;assert(!match(&ct,&p));checks++;
  tuple->dst.protonum=IPPROTO_ICMP;assert(!match(&ct,&p));checks++;
  tuple->dst.protonum=udp?IPPROTO_UDP:IPPROTO_TCP;tuple->src.l3num=family?AF_INET:AF_INET6;assert(!match(&ct,&p));checks++;
  assert(match(NULL,&p));checks++;
 }
 rtk_fc_pktHdr_t l2={0};struct nf_conn ct={0};assert(match(&ct,&l2));checks++;
 printf("PASS %u tuple cases: IPv4/IPv6 TCP/UDP, NAT original/reply, each tuple-field mismatch, inner/outer protocol mismatch and stateless L2\n",checks);
}
'''
for path in ('overlay/drivers/net/ethernet/realtek/rtl86900/FleetConntrackDriver/core/rtk_fc_internal.c','sdk/vendor/realtek-net/rtl86900/FleetConntrackDriver/core/rtk_fc_internal.c'):
 text=(root/path).read_text();short=text[text.index('rtk_fc_ret_t _rtk_fc_shortCutCheck('):];short=short[:short.index('\n#if defined(CONFIG_RTK_FC_SW_ACK_DELAY_WIDTH)')];tcp=body(text,'_rtk_fc_ct_tcp_state_decision')
 assert short.index('rtk_fc_ct_matches_plain_packet') < short.index('FLOW_SHORTCUT_HIT')
 assert 'ret = RTK_FC_RET_LRN_TRAP_TO_PS;' in short
 assert 'if (!rejected_ct) doDel = FALSE;' in short
 assert 'fc_db.flowTbl[flowTblIdx].cachedCt == rejected_ct' in short
 assert 'nf_conntrack_get(&rejected_ct->ct_general)' in short and 'nf_conntrack_put(&rejected_ct->ct_general)' in short
 assert tcp.index('protocol != IPPROTO_TCP') < tcp.index('RTK_FC_HELPER_PS_CT_RT_TCP_STATE_GET')
 mismatch=tcp[tcp.index('conntrack tuple mismatch'):]
 assert 'return RTK_FC_RET_LRN_TRAP_TO_PS;' in mismatch and 'dump_packet(' not in tcp
 with tempfile.TemporaryDirectory() as d:
  c=Path(d)/'check.c';exe=Path(d)/'check';c.write_text(prefix+body(text,'rtk_fc_ct_matches_plain_packet')+'\n'+tests)
  subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-fsanitize=address,undefined','-fno-omit-frame-pointer',str(c),'-o',str(exe)],check=True)
  subprocess.run([str(exe)],check=True)
 print('PASS source fallback/reference guards:',path)
driver=(root/'sdk/vendor/realtek-net/rtl86900/FleetConntrackDriver/core/rtk_fc_driver.c').read_text()
trap=driver[driver.index('if(ret == RTK_FC_RET_LRN_TRAP_TO_PS)'):][:400]
assert 'skip_data_caching = TRUE;' in trap and 'goto fwd_to_ps;' in trap
print('PASS driver trap path: forwards to protocol stack without relearning')
