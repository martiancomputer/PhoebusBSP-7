#!/usr/bin/env python3
"""Exercise the actual on-demand allocator functions with host substitutes."""
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
driver = root / 'overlay/drivers/net/wireless/realtek/g6_wifi_driver'
src = (driver / 'core/rtw_xmit.c').read_text()
net = (driver / 'os_dep/linux/os_intfs.c').read_text()
assert net.index('ret = rtw_prepare_tx_pool(') < net.index('ret = _netdev_open(')
assert 'if (is_primary_adapter(padapter) && rtw_prepare_tx_pool(padapter))' in src
assert '_rtw_memset(&padapter->xmitpriv, 0,' in net
assert 'if (pxmitpriv->pxmit_frame_buf == NULL)' not in src
pool = src[src.index('#define RTW_TX_POOL_BYTES'):src.index('\n#endif', src.index('#define RTW_TX_POOL_BYTES'))]
patch = (root / 'patches/rtl9607c-ubifs-zstd-on-demand.patch').read_text()
added = '\n'.join(l[1:] for l in patch.splitlines() if l.startswith('+'))
start = added.index('static int ubifs_prepare_compressor(')
prepare = added[start:added.index('\n}', start)+2]
assert added.count('ubifs_prepare_compressor(compr)') == 2
program = r'''
#include <assert.h>
#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdatomic.h>
#include <stdbool.h>
#define NR_XMITFRAME 4096
#define SIZE_PTR uintptr_t
#define N_BYTE_ALIGMENT(x,n) (((x)+(n)-1)&~((uintptr_t)(n)-1))
#define NULL_FRAMETAG 0
typedef unsigned char u8;
struct list_head {struct list_head *next, *prev;};
#define LIST_HEAD(x) struct list_head x = { &x, &x }
static void INIT_LIST_HEAD(struct list_head *h) { h->next=h->prev=h; }
static void list_add_tail(struct list_head *n, struct list_head *h) {
 n->prev=h->prev; n->next=h; h->prev->next=n; h->prev=n;
}
static void list_splice_tail_init(struct list_head *s, struct list_head *d) {
 d->prev->next=s->next; s->next->prev=d->prev; d->prev=s->prev; d->prev->next=d; INIT_LIST_HEAD(s);
}
typedef struct {pthread_mutex_t lock; struct list_head queue;} _queue;
struct xmit_priv { _queue free_xmit_queue; u8 *pxmit_frame_buf,*pallocated_frame_buf; int free_xmitframe_cnt; };
typedef struct {struct xmit_priv xmitpriv; bool netif_up,primary;} _adapter;
struct xmit_frame {struct list_head list; _adapter *padapter; int frame_tag;};
#define _rtw_spinlock_bh(l) assert(!pthread_mutex_lock(l))
#define _rtw_spinunlock_bh(l) assert(!pthread_mutex_unlock(l))
#define is_primary_adapter(a) ((a)->primary)
static int fail;
static atomic_int live;
static void *rtw_zvmalloc(size_t n) { if(fail)return NULL; live++; return calloc(1,n); }
static void rtw_vmfree(void *p,size_t n) { assert(n==NR_XMITFRAME*sizeof(struct xmit_frame)+4); live--; free(p); }
struct crypto_acomp {int initialized;};
static struct ubifs_compressor {struct crypto_acomp *cc; const char *capi_name;} zstd_compr, zlib_compr, other;
#define IS_ENABLED(x) 1
#define DEFINE_MUTEX(x) pthread_mutex_t x = PTHREAD_MUTEX_INITIALIZER
#define mutex_lock _rtw_spinlock_bh
#define mutex_unlock _rtw_spinunlock_bh
#define smp_load_acquire(x) __atomic_load_n((x), __ATOMIC_ACQUIRE)
#define smp_store_release(x,v) __atomic_store_n((x),(v),__ATOMIC_RELEASE)
#define IS_ERR(x) ((intptr_t)(x)<0)
#define PTR_ERR(x) ((intptr_t)(x))
static _Thread_local int nofs;
static int calls;
static unsigned memalloc_nofs_save(void) { assert(!nofs); return nofs=1; }
static void memalloc_nofs_restore(unsigned f) { assert(nofs && f); nofs=0; }
static struct crypto_acomp *crypto_alloc_acomp(const char *s, int a, int b) {
 assert(!s && !a && !b && nofs); calls++;
 if(fail)return (void *)(intptr_t)-ENOMEM;
 struct crypto_acomp *cc=malloc(sizeof(*cc)); cc->initialized=1; return cc;
}
''' + pool + '\n' + prepare + r'''
static void *activate(void *arg) {
 assert(!rtw_prepare_tx_pool(arg));
 assert(!ubifs_prepare_compressor(&zstd_compr));
 assert(!ubifs_prepare_compressor(&zlib_compr));
 assert(zlib_compr.cc->initialized && zstd_compr.cc->initialized && !nofs);
 return NULL;
}
int main(void) {
 _adapter a={0};
 struct xmit_priv *p=&a.xmitpriv;
 struct list_head *q=&p->free_xmit_queue.queue;
 pthread_t threads[8];
 assert(!pthread_mutex_init(&p->free_xmit_queue.lock,NULL));
 INIT_LIST_HEAD(q);
 fail=1;
 assert(rtw_prepare_tx_pool(&a)==-ENOMEM && !p->pallocated_frame_buf && q->next==q);
 assert(!ubifs_prepare_compressor(&other) && !calls);
 assert(ubifs_prepare_compressor(&zstd_compr)==-ENOMEM && !zstd_compr.cc && !nofs);
 assert(ubifs_prepare_compressor(&zlib_compr)==-ENOMEM && !zlib_compr.cc && !nofs);
 fail=0;
 for(int i=0;i<8;i++)assert(!pthread_create(&threads[i],NULL,activate,&a));
 for(int i=0;i<8;i++)assert(!pthread_join(threads[i],NULL));
 assert(live==1 && calls==4 && zstd_compr.cc!=zlib_compr.cc);
 for(int i=0;i<64;i++) {
  assert(!rtw_prepare_tx_pool(&a) && live==1);
  assert(p->free_xmitframe_cnt==NR_XMITFRAME);
  int count=0;
  for(struct list_head *it=q->next;it!=q;it=it->next) {
   assert(((struct xmit_frame *)it)->padapter==&a && it->next->prev==it);
   assert(++count<=NR_XMITFRAME);
  }
  assert(count==NR_XMITFRAME);
  a.primary=true; rtw_release_idle_tx_pool(&a); assert(live==1);
  a.primary=false; a.netif_up=true; rtw_release_idle_tx_pool(&a); assert(live==1);
  a.netif_up=false;
  struct list_head *busy=q->next;
  q->next=busy->next; q->next->prev=q; p->free_xmitframe_cnt--;
  rtw_release_idle_tx_pool(&a); assert(live==1);
  assert(!rtw_prepare_tx_pool(&a) && live==1);
  list_add_tail(busy,q); p->free_xmitframe_cnt++;
  rtw_release_idle_tx_pool(&a); rtw_release_idle_tx_pool(&a);
  assert(!live && !p->free_xmitframe_cnt && !p->pxmit_frame_buf && !p->pallocated_frame_buf);
  assert(q->next==q && q->prev==q);
 }
 free(zstd_compr.cc);free(zlib_compr.cc);
 pthread_mutex_destroy(&p->free_xmit_queue.lock);
}
'''
with tempfile.TemporaryDirectory() as tmp:
    exe = Path(tmp) / 'test'
    subprocess.run(['cc', '-std=gnu11', '-pthread', '-Wall', '-Wextra', '-Werror',
                    '-fsanitize=address,undefined', '-fno-sanitize-recover=all',
                    '-O1', '-g', '-x', 'c', '-', '-o', exe], input=program, text=True, check=True)
    subprocess.run([exe], check=True)
print('PASS TX lifetime, in-flight retention, concurrent first use, Zstd/deflate fallback and retry')
