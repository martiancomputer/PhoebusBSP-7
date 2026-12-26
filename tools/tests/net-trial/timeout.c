#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
typedef uint32_t u32;
typedef int32_t s32;
typedef uint8_t u8;
typedef struct node {
  struct node *next, *prev;
} _list;
typedef struct {
  _list head;
  int lock, qlen;
} _queue;
typedef struct {
  int netif_up, phl_role;
} _adapter;
struct sta_info {
  struct {
    u32 tx_tp_kbits, rx_tp_kbits;
  } sta_stats;
  _adapter *padapter;
  u32 txsc_amsdu_timeout;
};
struct txsc_amsdu_swq {
  struct sta_info *psta;
  _list timeout_list;
  u32 timeout_time;
  int ac;
};
struct dvobj_priv {
  _queue txsc_amsdu_timeout_queue;
  u32 txsc_amsdu_timeout_time, txsc_amsdu_timeout_set_time,
      txsc_amsdu_timeout[2];
};
struct rtw_phl_port_tsf {
  u32 tsf_l;
};
enum rtw_phl_status { RTW_PHL_STATUS_SUCCESS, RTW_PHL_STATUS_FAILURE };
static _adapter device = {1, 1};
static struct dvobj_priv d;
static struct txsc_amsdu_swq q[8];
static struct sta_info peer[8];
static u32 now_us, timer, delivered, writes, fault;
#define _TRUE 1
#define _FALSE 0
#define RTW_WARN(...)
#define dvobj_get_primary_adapter(d) (&device)
#define WIFI_ROLE_IS_ON_24G(a) 0
#define RTW_CANNOT_RUN(d) 0
#define rtw_is_adapter_up(a) ((a)->netif_up)
#define LIST_CONTAINOR(n, t, f) ((t *)((char *)(n) - offsetof(t, f)))
#define get_next(n) ((n)->next)
#define get_list_head(q) (&(q)->head)
#define rtw_is_list_empty(n) ((n)->next == (n))
#define rtl_phl_cmd_get_cur_tsf(hal, p, role, cmd, zero)                       \
  ((p)->tsf_l = now_us, fault ? RTW_PHL_STATUS_FAILURE : RTW_PHL_STATUS_SUCCESS)
#define rtw_core_set_gt3(a, e, t)                                              \
  do {                                                                         \
    assert((a) == &device && (t) >= 1000);                                     \
    timer = now_us + (t);                                                      \
    writes++;                                                                  \
  } while (0)
static void _rtw_spinlock_bh(int *l) {
  assert(*l == 0);
  *l = 1;
}
static void _rtw_spinunlock_bh(int *l) {
  assert(*l == 1);
  *l = 0;
}
static void init(_list *n) { n->next = n->prev = n; }
static void rtw_list_insert_tail(_list *n, _list *h) {
  n->next = h;
  n->prev = h->prev;
  h->prev->next = n;
  h->prev = n;
}
static void rtw_list_delete(_list *n) {
  n->next->prev = n->prev;
  n->prev->next = n->next;
  init(n);
}
static void list_move_tail(_list *n, _list *h) {
  rtw_list_delete(n);
  rtw_list_insert_tail(n, h);
}
static void txsc_amsdu_timeout_tx(struct sta_info *p, int ac);
#include "timer-source.h"
static void txsc_amsdu_timeout_tx(struct sta_info *p, int ac) {
  assert(!d.txsc_amsdu_timeout_queue.lock && p == peer + ac);
  txsc_amsdu_swq_del_timeout_list(&d, q + ac);
  assert(!(delivered & (1u << ac)));
  delivered |= 1u << ac;
}
static void reset(u32 start) {
  d = (struct dvobj_priv){.txsc_amsdu_timeout = {10000, 4000}};
  init(&d.txsc_amsdu_timeout_queue.head);
  now_us = start;
  timer = writes = delivered = fault = 0;
  for (int i = 0; i < 8; i++) {
    q[i] = (struct txsc_amsdu_swq){.psta = peer + i, .ac = i};
    init(&q[i].timeout_list);
    peer[i].padapter = &device;
    peer[i].sta_stats.rx_tp_kbits = (i % 2 ? 100 : 0) << 10;
  }
}
int main(void) {
  reset(100000);
  txsc_amsdu_swq_add_timeout_list(&d, q);
  now_us += 1000;
  txsc_amsdu_swq_add_timeout_list(&d, q + 1);
  now_us += 4000;
  txsc_amsdu_timeout_hdl(&d);
  printf("At 5 ms, delivered mask %u, next wake in %u us\n", delivered,
         timer - now_us);
#ifdef BEFORE
  assert(delivered == 0);
  return 0;
#else
  assert(delivered == 2 && timer - now_us == 5000);
  now_us = timer;
  txsc_amsdu_timeout_hdl(&d);
  assert(delivered == 3);
  for (u32 i = 0; i < 20000; i++) {
    reset(UINT32_MAX - i);
    for (int j = 0; j < 8; j++)
      txsc_amsdu_swq_add_timeout_list(&d, q + j);
    assert(timer - now_us == 4000);
    now_us = timer;
    txsc_amsdu_timeout_hdl(&d);
    assert(delivered == 0xaa && timer - now_us == 6000);
    now_us = timer;
    txsc_amsdu_timeout_hdl(&d);
    assert(delivered == 255 && d.txsc_amsdu_timeout_queue.qlen == 0);
  }
  reset(0);
  txsc_amsdu_swq_add_timeout_list(&d, q);
  assert(writes == 1);
  fault = 1;
  txsc_amsdu_timeout_hdl(&d);
  assert(delivered == 1 && !d.txsc_amsdu_timeout_queue.qlen);
  puts("PASS mixed deadlines, simultaneous enqueue, failed TSF read, 20000 "
       "wrap positions");
#endif
}
