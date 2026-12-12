# Memory profiling on RTL9607Cv2

The rc5 configuration includes page owner, allocation-site profiling, kmemleak,
SLUB statistics, stack traces, debugfs and memory-initialization diagnostics.
Allocation tracking and automatic leak scans are disabled by default.

For allocation-site profiling, append `sysctl.vm.mem_profiling=1` to the kernel
command line. Read `/proc/allocinfo` after boot. Profiling support must be enabled
at boot before the runtime `vm.mem_profiling` switch can activate tracking.

For page ownership, append `page_owner=on`. As root, mount debugfs and capture
its page-owner report to RAM or the external logging host.

```sh
mount -t debugfs -o mode=0700,nosuid,nodev,noexec debugfs /sys/kernel/debug
cat /sys/kernel/debug/page_owner > /run/page-owner.txt
cat /proc/allocinfo > /run/allocinfo.txt
cat /proc/slabinfo > /run/slabinfo.txt
```

For a manual leak investigation, boot with `kmemleak=on`, exercise the workload,
and request a scan explicitly.

```sh
echo scan > /sys/kernel/debug/kmemleak
cat /sys/kernel/debug/kmemleak
```

Page-owner metadata, allocation tags, stack storage and the kmemleak object pool
consume RAM themselves. Compare an untracked boot with an instrumented boot of
the same kernel. `/proc/meminfo` does not include permanent kernel reservations
in `MemTotal`; its `MemAvailable` field describes reclaimable allocation capacity.

The captured rc3 baseline reported 262,144 KiB physical RAM and 52,308 KiB
reserved initially. It subsequently released 18,932 KiB of init memory. The
remaining reservation is 33,376 KiB, leaving `MemTotal` at 228,768 KiB. Kernel
code, read-only data, writable data and BSS account for 30,553 KiB of that
reservation. The remaining 2,823 KiB includes architecture and allocator
bookkeeping and alignment. The rc5 section report must be measured separately
because the profiling configuration changes these sizes.

## Measured reservation increase

The following values distinguish usable memory from free memory and from
ordinary userspace allocations. The physical map contains all 65,536 pages
(256 MiB), with no Device Tree reserved-memory region and no CMA reservation.

| Captured build/accounting | Physical KiB | Initial reserved KiB | Released init KiB | Remaining reserved KiB | `MemTotal` KiB | `MemTotal` MiB |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Earlier rc3 boot | 262,144 | 52,308 | 18,932 | 33,376 | 228,768 | 223.41 |
| Current rc5, including 1.22–1.28 | 262,144 | 58,172 | 20,696 | 37,476 | 224,668 | 219.40 |

The measured reduction between these two boot records is **4,100 KiB**, or
**4.00 MiB**. The current init-memory release exactly explains the transition
from the initial reservation to the remaining reservation; this evidence does
not indicate an unreleased initramfs allocation. The boot line's `available`
number is free memory at that instant, not `MemTotal`.

A retained-ELF comparison provides a closely matching permanent-footprint
increase of 3,935,040 bytes (3.75 MiB). BSS grows by 1,874,752 bytes, of which
1,856,000 bytes are the newly compiled kmemleak early-object pool:
`mm/kmemleak.c` declares a static array using
`CONFIG_DEBUG_KMEMLEAK_MEM_POOL_SIZE=16000`. Runtime default-off settings do not
remove that static BSS allocation. Text, initialized data, rodata and alignment
grow by another 2,060,288 bytes. Newly enabled tracing and memory-debug options
are among the configuration changes; symbol names and offsets alone grow by
412,403 bytes. The exact attribution of the remaining initialized-section
increase requires controlled builds from the same source revision.

The large vendor `hw_info`, object, flow-entry, descriptor, buffer, header and
LLC pools have unchanged sizes in the compared ELFs. They contribute to the
baseline footprint but do not explain this increase. Runtime-disabled page
owner and inactive allocation profiling do not establish that page-extension
metadata has been allocated; their runtime state must be checked separately.

An intermediate saved rc5 measurement was 223,948 KiB (218.70 MiB). The current
224,668 KiB is 720 KiB higher than that measurement. Do not treat a KiB value
divided by 1,000 as a MiB value, or infer a continuing leak from rounded labels.

The diagnostic baseline retained all profiling features and their static cost.
Revision 1.32 now reclaims the unused kmemleak early pool after a boot-disabled
detector has finished cleanup, while retaining normal `kmemleak=on` support.
Other diagnostic settings remain available. Moving identical permanent buffers into managed
allocations can increase `MemTotal` without increasing actual available RAM;
that accounting change must not be reported as a memory saving. Stripping
non-allocated debug information from the host ELF also does not reduce target
resident memory.

## Live debug-kernel reconciliation

A RAM-booted debug kernel with `memblock=debug` and the root-only
`rtl9607c-memory` adapter measured all 65,536 pages. Managed pages plus live
reserved pages reconcile exactly, with zero residual. The 37,476 KiB reservation
is 26,148 KiB permanent kernel image, 8,328 KiB page-rounded BSS, 2,304 KiB
struct-page array, 4 KiB zero page, and 692 KiB early boot storage. Allocation
call sites identify the latter as 432 KiB embedded per-CPU storage, 192 KiB boot
hash tables, 20 KiB exception setup, 44 KiB small device-tree/boot metadata and
the reserved first 4 KiB page. Shared boundary pages are counted only once.
The init range is no longer PageReserved even where retained memblock tables
still contain its old reservation. No pages were reclaimed or reclassified.

## Reclamation implemented in 1.32

Normal default-off boots now return the unused kmemleak fallback pool's
1,816 KiB to the allocator. The pool occupies isolated, page-aligned storage.
Eligibility is latched before interrupts/SMP and before object-cache creation;
cleanup checks closed tracking gates, empty object trees/lists, drained RCU
callbacks and return of every pool slot before freeing pages. An outstanding
reference retains the pool. Booting with `kmemleak=on` keeps the normal caches,
scanner and fallback storage. Disabling it later in that boot deliberately does
not reclaim the pool, avoiding a wider allocator-hook concurrency change.

Other reductions share identical RTL8192F lookup/firmware backing without
removing variants, reclaim proven init-only PCI helpers, and enable linker
elimination of unreachable sections. Vendor hot sections are explicitly kept.
The full linked candidate retains all 81 opaque-section function/data symbols
and all 10,016 baseline kernel exports. All 33 TX-power variants preserve their
complete token sequences; the normal and MP firmware payloads remain identical
to their prior contents. Build admission rejects changed alias contents.

| Measurement | Prior default-off image | 1.32 default-off image |
| --- | ---: | ---: |
| `MemTotal` | 224,668 KiB | 227,780 KiB |
| Live reserved memory | 37,476 KiB | 34,364 KiB |
| Physical pages | 65,536 | 65,536 |
| Reserved/managed reconciliation residual | 0 | 0 |

The net measured gain is **3,112 KiB = 3.039 MiB**. This is an allocator-visible
page gain, not a change to the reported physical RAM size or relocation of the
same buffers into heap allocations. Alignment, overlapping reductions and boot
metadata make individual object-size estimates unsuitable for summing into a
claimed total.

Hardware tests booted the same image with kmemleak on and off. The enabled boot
retained the pool and completed a manual scan; the disabled boot logged the
1,816 KiB pool release. Both Wi-Fi APs and the full s6 bundle started. A single
10-second wired endpoint TCP sanity test measured 234.5 versus 234.2 Mbit/s;
this is not a complete forwarding, Wi-Fi throughput or long-term stability gate.

## Firmware 1.41 baseline for access, SQM and DNS work

Sampled every two seconds using `tools/profile-router-memory.py`. All figures
are medians in KiB. The short transfer terminated on the router over SSH.
The test did not control other traffic, isolate idle or measure routed throughput.

| Phase | Samples | MemAvailable | Slab | SReclaimable | SUnreclaim |
| --- | ---: | ---: | ---: | ---: | ---: |
| Normal use | 4 | 85,714 | 53,516 | 2,756 | 50,760 |
| Transfer | 7 | 81,596 | 53,908 | 2,772 | 51,136 |
| Recovery | 12 | 80,696 | 53,884 | 2,772 | 51,112 |

The 34,372 KiB difference between physical RAM and `MemTotal` (227,772 KiB)
is outside allocator-managed memory. Slab is already inside that total.
Only 352 KiB separates the normal and recovery medians for unreclaimable slab.
This short run cannot establish long-term growth.

Largest visible caches in normal use, estimated from slab count and order,
were kmalloc-8k (7,136 KiB), kmalloc-128 (3,248), skbuff_head_cache (2,272),
kmalloc-2k (2,080), kernfs_node_cache (2,012) and kmalloc-512 (1,904).
The packet metadata cache excludes external packet data. Connection tracking
accounted for about 304 KiB. kmalloc-2k grew by 160 KiB under load. Generic
size classes mix callers, so these figures cannot identify a radio pool.
Named caches alone leave about 19 MiB of the slab total unexplained.
Linux also charges large kmalloc allocations to unreclaimable slab in
`mm/slub.c`. Attribution requires allocation-site data, which was unavailable
on this boot. No driver pools were cut and no permanent RAM saving is claimed.

For the next comparison, capture a quiet interval and matched LAN-to-WAN runs
with and without SQM and filtering, followed by cooldown. Include radio retry
and packet-loss counters. Track the compressed system image retained in RAM
separately from program RSS. The optional engine increases that image even
when filtering is off. Run the management PSS sampler as root so it can also
identify the Go guard. Collect DNS engine RSS and latency separately.

## Revision 1.43 and the split-engine 1.44 build

A 1.43 sample had 227,772 KiB managed, 76,276 KiB available, 53,544 KiB
of slab, 50,628 KiB unreclaimable slab and 32,636 KiB shmem. The slab
difference from the normal 1.41 median was only +28 KiB. A second sample
showed 53,528 KiB of slab. The named SLUB caches accounted for approximately
33,784 KiB that time. Large allocations need allocation-site profiling for
attribution. The FC driver reports 7,882 KiB including its database and
malloc components. These counters overlap other memory accounting, so do
not add them to total slab or treat all of them as recoverable.

The compressed program image on 1.43 occupied 27,352 KiB. The 1.44
split-engine image occupies 18,256 KiB. This removes 9,096 KiB from
the RAM-resident program file. It is a build comparison, not a measured
decrease in running slab or RSS. Install the matching signed engine package
before switching an enabled DNS installation to this variant.

For the next controlled profiling boot, use the kernel argument
`sysctl.vm.mem_profiling=1` and compare matched samples with
`tools/profile-router-memory.py <host> --phase normal --allocations`.
The option reports the largest allocation sites when available. A null
or empty list cannot be used to infer there are no large allocations.
Do not read hardware ring dump files for memory profiling.
