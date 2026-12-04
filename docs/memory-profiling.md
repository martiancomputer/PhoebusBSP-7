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
