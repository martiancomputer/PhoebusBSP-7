#!/usr/bin/env python3
"""Exercise the patched pool/cleanup functions, without touching kernel memory.
The real patch is applied to a private pristine source copy. Kernel allocators,
RCU and scan serialization are explicit host stubs; the pool allocator, free,
reclaim helper and cleanup worker are extracted from that result (only an unused work argument is consumed).
"""
from pathlib import Path
import subprocess,tempfile,re

b=Path(__file__).resolve().parents[1]
source=b/'build/pristine/linux-7.4-rc5/mm/kmemleak.c'
def function(text,name):
    match=re.search(r'^static[^\n]*\b'+re.escape(name)+r'\([^;]*?\)\n\{',text,re.M)
    if not match:raise AssertionError('function not found: '+name)
    return text[match.start():text.index('\n}',match.end())+2]

with tempfile.TemporaryDirectory() as directory:
    root=Path(directory);(root/'mm').mkdir()
    (root/'mm/kmemleak.c').write_text(source.read_text())
    subprocess.run(['patch','-s','-d',str(root),'-p1','-i',str(b/'patches/kmemleak-boot-pool-reclaim.patch')],check=True)
    s=(root/'mm/kmemleak.c').read_text()
    pool=s[s.index('static union {',s.index('/* memory pool allocation */')):s.index('/* search tree for object boundaries */')]
    alloc=function(s,'mem_pool_alloc');free=function(s,'mem_pool_free')
    reclaim=function(s,'kmemleak_reclaim_boot_pool');worker=function(s,'kmemleak_do_cleanup')
    # Kernel builds allow unused workqueue parameters; explicitly consume this
    # argument in the host harness without suppressing compiler diagnostics.
    worker=worker.replace('{\n','{\n (void)work;\n',1)
    disable=function(s,'kmemleak_disable')
    boot=function(s,'kmemleak_boot_config')
    init_start=s.index('void __init kmemleak_init(void)')
    init=s[init_start:s.index('\n}',init_start)+2]
    program=r'''#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
#include <errno.h>
#define __init
#define PAGE_SIZE 4096UL
#define PAGE_ALIGN(x) (((x)+PAGE_SIZE-1)&~(PAGE_SIZE-1))
#define __aligned(x) __attribute__((aligned(x)))
#define ARRAY_SIZE(x) (sizeof(x)/sizeof((x)[0]))
#define ARRAY_END(x) ((x)+ARRAY_SIZE(x))
#define CONFIG_DEBUG_KMEMLEAK_MEM_POOL_SIZE 16000
#define LIST_HEAD(x) struct list_head x={&(x),&(x)}
#define INIT_LIST_HEAD(p) ((p)->next=(p),(p)->prev=(p))
#define list_empty(p) ((p)->next==(p))
#define list_first_entry_or_null(head,type,member) (list_empty(head)?NULL:(type *)((char *)(head)->next - offsetof(type,member)))
#define RB_EMPTY_ROOT(p) (!(p)->nodes)
#define raw_spin_lock_irqsave(lock,flags) ((void)(lock),(flags)=0)
#define raw_spin_unlock_irqrestore(lock,flags) ((void)(lock),(void)(flags))
#define gfp_nested_mask(gfp) (gfp)
#define pr_warn_once(...) (++warnings)
#define WARN_ON_ONCE(condition) ((condition)?(++warnings,1):0)
#define pr_info(...) ((void)0)
#define mutex_lock(p) do {assert(!*(p));*(p)=1;} while(0)
#define mutex_unlock(p) do {assert(*(p));*(p)=0;} while(0)
struct list_head {struct list_head *next,*prev;};
/* Native host layout; the target ELF independently verifies MIPS pool size. */
struct kmemleak_object {struct list_head object_list;unsigned char rest[100];};
struct work_struct {int unused;};
struct rb_root {unsigned nodes;};
typedef unsigned char u8;typedef int gfp_t;
static void list_del(struct list_head *p){p->prev->next=p->next;p->next->prev=p->prev;}
static void list_add(struct list_head *p,struct list_head *head){p->next=head->next;p->prev=head;head->next->prev=p;head->next=p;}
static unsigned long list_count_nodes(struct list_head *head){unsigned long n=0;for(struct list_head *p=head->next;p!=head;p=p->next)n++;return n;}
static int kmemleak_lock,scan_mutex,warnings,released,barriers,slab_fails,slab_allocations;
static unsigned long managed_pages;
static void *object_cache,*scan_area_cache;
static int kmemleak_error,kmemleak_enabled,kmemleak_free_enabled,kmemleak_found_leaks;
static struct rb_root object_tree_root,object_phys_tree_root,object_percpu_tree_root;
static LIST_HEAD(object_list);static LIST_HEAD(gray_list);
static struct kmemleak_object *held;
static void *kmem_cache_alloc_noprof(void *cache,gfp_t gfp){(void)cache;(void)gfp;if(slab_fails)return NULL;slab_allocations++;return calloc(1,sizeof(struct kmemleak_object));}
static void kmem_cache_free(void *cache,void *object){(void)cache;free(object);}
'''+pool+alloc+'\n'+free+r'''
static void rcu_barrier(void){barriers++;if(held){mem_pool_free(held);held=NULL;}}
static unsigned long free_reserved_area(void *start,void *end,int poison,const char *name){
 (void)poison;(void)name;
 assert(scan_mutex&&barriers&&kmemleak_error&&!kmemleak_enabled&&!kmemleak_free_enabled);
 assert(!kmemleak_boot_pool_disabled&&!mem_pool_free_count&&list_empty(&mem_pool_free_list));
 assert(start==&mem_pool_storage&&(u8*)end==(u8*)start+sizeof(mem_pool_storage));
 assert(!((uintptr_t)start%PAGE_SIZE)&&!((uintptr_t)end%PAGE_SIZE));
 assert(list_empty(&object_list)&&list_empty(&gray_list));
 released++;unsigned long pages=((u8*)end-(u8*)start)/PAGE_SIZE;
 managed_pages+=pages;memset(start,0xa5,(u8*)end-(u8*)start);return pages;
}
static void stop_scan_thread(void){}
static void __kmemleak_do_cleanup(void){
 while(!list_empty(&object_list)){
  struct kmemleak_object *object=list_first_entry_or_null(&object_list,struct kmemleak_object,object_list);
  list_del(&object->object_list);mem_pool_free(object);
 }
}
'''+reclaim+'\n'+worker+r'''
static int kmemleak_late_initialized,cleanup_work,kmemleak_skip_disable,scheduled,stack_requests,registrations;
static unsigned long jiffies_min_age,jiffies_scan_wait;
static char _sdata[1],_edata[1],__bss_start[1],__bss_stop[1],__start_ro_after_init[1],__end_ro_after_init[1];
#define GFP_ATOMIC 0
#define KMEMLEAK_GREY 0
#define SLAB_NOLEAKTRACE 0
#define MSECS_MIN_AGE 1
#define MSECS_SCAN_WAIT 1
#define SECS_SCAN_WAIT 1
#define secs_to_jiffies(x) (x)
#define msecs_to_jiffies(x) (x)
#define KMEM_CACHE(type,flags) ((void *)(uintptr_t)1)
static int cmpxchg(int *p,int old,int value){int prior=*p;if(prior==old)*p=value;return prior;}
static void schedule_work(int *work){(void)work;scheduled++;}
static void stack_depot_request_early_init(void){stack_requests++;}
static void create_object(unsigned long p,size_t n,int color,gfp_t gfp){(void)p;(void)n;(void)color;(void)gfp;registrations++;}
'''+disable+'\n'+boot+'\n'+init+r'''
static void reset(void){
 object_cache=scan_area_cache=NULL;kmemleak_error=1;kmemleak_enabled=kmemleak_free_enabled=0;
 kmemleak_found_leaks=0;kmemleak_boot_pool_disabled=true;mem_pool_free_count=ARRAY_SIZE(mem_pool);
 INIT_LIST_HEAD(&object_list);INIT_LIST_HEAD(&gray_list);INIT_LIST_HEAD(&mem_pool_free_list);
 object_tree_root.nodes=object_phys_tree_root.nodes=object_percpu_tree_root.nodes=0;
 kmemleak_late_initialized=kmemleak_skip_disable=scheduled=stack_requests=registrations=0;
 warnings=released=barriers=slab_fails=slab_allocations=scan_mutex=0;managed_pages=100;held=NULL;
}
int main(void){
 unsigned long pool_pages=sizeof(mem_pool_storage)/PAGE_SIZE;
 assert(sizeof(mem_pool_storage)==PAGE_ALIGN(sizeof(struct kmemleak_object)*16000));
 /* Exercise real boot option parsing and initialization eligibility. */
 reset();kmemleak_boot_pool_disabled=false;kmemleak_error=0;kmemleak_enabled=kmemleak_free_enabled=1;
 kmemleak_init();
#ifdef CONFIG_DEBUG_KMEMLEAK_DEFAULT_OFF
 assert(kmemleak_boot_pool_disabled&&!object_cache&&!kmemleak_enabled);
#else
 assert(!kmemleak_boot_pool_disabled&&object_cache&&kmemleak_enabled);
#endif
 reset();kmemleak_boot_pool_disabled=false;kmemleak_error=0;kmemleak_enabled=kmemleak_free_enabled=1;
 assert(!kmemleak_boot_config("off"));kmemleak_init();assert(kmemleak_boot_pool_disabled&&!object_cache);
 kmemleak_do_cleanup(NULL);assert(released==1);
 reset();kmemleak_boot_pool_disabled=false;kmemleak_error=0;kmemleak_enabled=kmemleak_free_enabled=1;
 assert(!kmemleak_boot_config("on"));kmemleak_init();assert(!kmemleak_boot_pool_disabled&&object_cache&&scan_area_cache&&stack_requests==1&&registrations>=2);
 kmemleak_late_initialized=1;kmemleak_disable();assert(scheduled==1&&!kmemleak_enabled);
 kmemleak_do_cleanup(NULL);assert(!released); /* runtime off is deliberately retained */
 assert(kmemleak_boot_config(NULL)==-EINVAL&&kmemleak_boot_config("invalid")==-EINVAL);
 /* Cold boot disabled: allocated early objects are synchronously returned. */
 reset();for(int i=0;i<37;i++){struct kmemleak_object *o=mem_pool_alloc(0);assert(o);list_add(&o->object_list,&object_list);}
 kmemleak_do_cleanup(NULL);assert(released==1&&managed_pages==100+pool_pages&&barriers==1&&!warnings);
 kmemleak_do_cleanup(NULL);assert(released==1); /* no double free */
 assert(!mem_pool_alloc(0)); /* detached exhausted bookkeeping never reuses freed pages */
 /* Queued-return model: drain callbacks BEFORE checking every object returned. */
 reset();held=mem_pool_alloc(0);kmemleak_do_cleanup(NULL);assert(released==1&&!held);
 /* Unreturned reference: refuse reclamation even if all trees/lists are empty. */
 reset();struct kmemleak_object *outstanding=mem_pool_alloc(0);
 kmemleak_do_cleanup(NULL);assert(!released&&managed_pages==100&&warnings);
 mem_pool_free(outstanding);kmemleak_do_cleanup(NULL);assert(released==1);
 /* Any live detector/cache/reader state must retain the pool. */
 for(int guard=0;guard<9;guard++){
  reset();struct list_head dummy;INIT_LIST_HEAD(&dummy);
  switch(guard){case 0:kmemleak_error=0;break;case 1:kmemleak_enabled=1;break;case 2:kmemleak_free_enabled=1;break;
   case 3:object_cache=(void*)1;break;case 4:scan_area_cache=(void*)1;break;case 5:list_add(&dummy,&object_list);break;
   case 6:list_add(&dummy,&gray_list);break;case 7:object_tree_root.nodes=1;break;case 8:object_percpu_tree_root.nodes=1;break;}
  mutex_lock(&scan_mutex);kmemleak_reclaim_boot_pool();mutex_unlock(&scan_mutex);assert(!released&&warnings&&managed_pages==100);
 }
 /* Enabled/on and runtime-off-after-on retain functional slab/fallback paths. */
 reset();kmemleak_boot_pool_disabled=false;object_cache=(void*)1;
 struct kmemleak_object *slab=mem_pool_alloc(0);assert(slab&&slab_allocations==1);mem_pool_free(slab);
 slab_fails=1;struct kmemleak_object *fallback=mem_pool_alloc(0);assert(fallback==&mem_pool[15999]);mem_pool_free(fallback);
 kmemleak_do_cleanup(NULL);assert(!released&&managed_pages==100&&mem_pool_free_count==15999);
 puts("PASS actual pool/cleanup functions: page-exclusive pool pages reclaimed, early-object cleanup, RCU-before-free, outstanding-reference guards, double-free prevention, boot-on/runtime fallback retained");return 0;
}
'''
    test=root/'test.c';exe=root/'test';test.write_text(program)
    for default_off in (False,True):
        command=['cc','-std=gnu11','-Wall','-Wextra','-Werror','-fsanitize=address,undefined']
        if default_off:command.append('-DCONFIG_DEBUG_KMEMLEAK_DEFAULT_OFF=1')
        subprocess.run(command+[str(test),'-o',str(exe)],check=True)
        subprocess.run([str(exe)],check=True)
