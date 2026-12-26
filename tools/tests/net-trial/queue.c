/* Test the actual driver queue functions using an intrusive FIFO and lock
 * checks. */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
#define CONFIG_SWQ_SKB_ARRAY_LIMIT
#define _FAIL 0
#define _SUCCESS 1
#define DBG_COUNTER(x)
#define unlikely(x) (x)
#define adapter_to_dvobj(a) ((a)->dev)
#define dvobj_to_swq(d) (&(d)->swq)
struct sk_buff {
  struct sk_buff *next;
};
struct sk_buff_head {
  struct sk_buff *first, *last;
  u32 len;
};
struct swq_priv {
  int lock;
  struct sk_buff_head swq_skb_array[70];
};
struct dvobj_priv {
  struct swq_priv swq;
};
typedef struct {
  struct dvobj_priv *dev;
  u32 swq_limit_threshold, skb_array_enqueue_ptr, skb_array_dequeue_ptr;
} _adapter;
static struct dvobj_priv dev;
static void _rtw_spinlock_bh(int *l) {
  assert(*l == 0);
  *l = 1;
}
static void _rtw_spinunlock_bh(int *l) {
  assert(*l == 1);
  *l = 0;
}
#define skb_queue_len(h) ((h)->len)
#define skb_queue_len_lockless(h) ((h)->len)
static void __skb_queue_tail(struct sk_buff_head *h, struct sk_buff *s) {
  assert(dev.swq.lock);
  s->next = NULL;
  if (h->last)
    h->last->next = s;
  else
    h->first = s;
  h->last = s;
  h->len++;
}
static struct sk_buff *__skb_dequeue(struct sk_buff_head *h) {
  assert(dev.swq.lock);
  struct sk_buff *s = h->first;
  if (s) {
    h->first = s->next;
    if (!h->first)
      h->last = NULL;
    s->next = NULL;
    h->len--;
  }
  return s;
}
#include "queue-source.h"
int main(void) {
  static struct sk_buff packets[VW_SWQ_SKB_NR];
  _adapter a = {.dev = &dev};
  for (int i = 0; i < 70; i++) {
    for (int j = 0; j < VW_SWQ_SKB_NR - 1; j++)
      assert(vw_skb_enq(&a, i, &packets[j]));
    assert(!vw_skb_enq(&a, i, &packets[VW_SWQ_SKB_NR - 1]));
    assert(vw_skb_len(&a, i) == VW_SWQ_SKB_NR - 1);
    for (int j = 0; j < VW_SWQ_SKB_NR - 1; j++)
      assert(vw_skb_deq(&a, i) == &packets[j]);
    assert(!vw_skb_deq(&a, i) && !vw_skb_len(&a, i));
  }
  a.swq_limit_threshold = 3;
  for (int i = 0; i < 100; i++) {
    assert(vw_skb_enq(&a, 0, packets));
    assert(vw_skb_enq(&a, 69, packets + 1));
    assert(!vw_skb_enq(&a, 4, packets + 2));
    assert(vw_skb_deq(&a, 69) == packets + 1);
    assert(vw_skb_deq(&a, 0) == packets);
  }
  puts("PASS 70 FIFOs, 4095 usable packets per queue, overflow, global limit "
       "and wrap");
}
