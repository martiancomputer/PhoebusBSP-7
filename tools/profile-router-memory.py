#!/usr/bin/env python3
"""Read the kernel's memory counters over SSH. No debug mounts or router-side dumps."""
import argparse
import heapq
import json
import subprocess
import time

PAGE_KIB = 4  # RTL9607C, CONFIG_PAGE_SIZE_4KB
TOP = 30


def sites(lines):
    for row in lines:
        fields = row.split()
        if len(fields) >= 3 and fields[0].isdecimal() and fields[1].isdecimal():
            yield int(fields[0]), int(fields[1]), ' '.join(fields[2:])


def stacks(lines):
    frames = []
    for row in lines:
        label, _, value = row.partition(':')
        if label.strip() == 'nr_base_pages':
            if frames and value.strip().isdecimal():
                yield int(value), tuple(frames)
            frames = []
        elif row.strip():
            frames.append(row.strip())
        else:
            frames = []


def owner_summary(entries):
    # Large kmalloc pages count as slab but have no named SLUB cache.
    # Use all stacks before truncation, and count each stack only once.
    large = sum(n for n, frames in entries
                if any(f.split('+', 1)[0].lstrip('_').startswith('kmalloc_large')
                       for f in frames))
    return large * PAGE_KIB


def counters(data):
    info, slab = data.split('slabinfo - version:', 1)
    mem = {line.split(':')[0]: int(line.split()[1])
           for line in info.splitlines() if line.endswith('kB')}
    caches = {}
    for line in slab.splitlines()[2:]:
        fields = line.split()
        if len(fields) < 16 or fields[6] != ':':
            continue
        active, count, size = map(int, fields[1:4])
        caches[fields[0]] = dict(active=active, total=count, object_bytes=size,
                                 object_kib=count * size // 1024,
                                 estimated_kib=int(fields[5]) * int(fields[14]) * PAGE_KIB)
    cache_kib = sum(c['estimated_kib'] for c in caches.values())
    return dict(memory=mem, caches=caches, cache_pages_kib=cache_kib,
                slab_outside_caches_kib=mem['Slab'] - cache_kib,
                sockets=slab.split('sockets:')[-1].strip().splitlines()[:6])


def main():
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument('host')
    cli.add_argument('--port', type=int, default=20001)
    cli.add_argument('--identity')
    cli.add_argument('--phase', required=True)
    cli.add_argument('--samples', type=int, default=1)
    cli.add_argument('--allocations', action='store_true', help='Require active allocation-site tracking')
    cli.add_argument('--page-owners', action='store_true', help='Read aggregated page-owner stacks from mounted debugfs')
    args = cli.parse_args()
    if args.samples < 1:
        cli.error('--samples must be positive')
    ssh = ['ssh', '-o', 'BatchMode=yes', '-o', 'ConnectTimeout=4', '-p', str(args.port)]
    if args.identity:
        ssh += ['-i', args.identity]
    ssh += ['--', args.host]

    def read(command):
        return subprocess.check_output(ssh + [command], text=True, timeout=45)

    for i in range(args.samples):
        sample = counters(read('cat /proc/meminfo /proc/slabinfo /proc/net/sockstat'))
        sample.update(allocations=None, phase=args.phase, time=time.time())
        if args.allocations:
            # Never mistake a missing profiler or a non-root session for zero allocations.
            if read('cat /proc/sys/vm/mem_profiling').strip() != '1':
                raise SystemExit('Allocation profiling is off. Boot the profiling image first.')
            top = heapq.nlargest(TOP, sites(read('cat /proc/allocinfo').splitlines()))
            if not top or not top[0][0]:
                raise SystemExit('No active allocation sites reported')
            sample['allocations'] = [dict(bytes=size, objects=count, site=site)
                                     for size, count, site in top]
        if args.page_owners:
            # show_stacks groups pages by allocation stack in the kernel. Avoid
            # per-page dumps, temporary files, and changing global thresholds.
            path = '/sys/kernel/debug/page_owner_stacks/show_stacks'
            data = read(f'if test -r {path}; then cat {path}; fi')
            entries = list(stacks(data.splitlines()))
            sample['large_kmalloc_kib'] = owner_summary(entries)
            top = heapq.nlargest(TOP, entries)
            if not top or not top[0][0]:
                raise SystemExit('No live page-owner stacks. Check page_owner=on, debugfs mount and root access.')
            sample['page_owners'] = [dict(pages=n, kib=n * PAGE_KIB, stack=frames)
                                     for n, frames in top]
        print(json.dumps(sample), flush=True)
        if i + 1 < args.samples:
            time.sleep(2)


if __name__ == '__main__':
    main()
