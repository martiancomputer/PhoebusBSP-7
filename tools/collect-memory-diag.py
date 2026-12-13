#!/usr/bin/env python3
"""Reconcile a private RTL9607C debug capture without changing target memory.

Inputs are saved root-only debugfs output and optionally complete memblock=debug
boot logs, /proc/meminfo and a raw /proc/kpageflags snapshot. Physical ranges use
exclusive ends. Allocation callers are evidence, never guessed from addresses.
"""
import argparse
from collections import Counter
import json
from pathlib import Path
import re
import struct


def parse_diag(text):
    records = {'objects': [], 'reserved': [], 'reservations': [], 'owner_pages': Counter()}
    for raw in text.splitlines():
        line = raw.strip()
        if line.startswith(('page_size ', 'struct_page_size ', 'managed_pages ')):
            key, value = line.split()
            records[key] = int(value)
        elif line.startswith(('object ', 'reservation ', 'reserved ')):
            kind, owner, first, last, amount = line.split()
            start, end = int(first, 16), int(last, 16)
            if end <= start:
                raise ValueError('empty/reversed diagnostic range')
            item = {'owner': owner, 'start': start, 'end': end}
            key, value = amount.split('=')
            item[key] = int(value)
            records[{'object': 'objects', 'reservation': 'reservations', 'reserved': 'reserved'}[kind]].append(item)
        elif line.startswith('owner_pages '):
            _, owner, pages = line.split()
            records['owner_pages'][owner] += int(pages)
        elif line.startswith('totals '):
            records['totals'] = {key: int(value) for key, value in (part.split('=') for part in line.split()[1:])}
    if 'totals' not in records or 'page_size' not in records:
        raise ValueError('complete RTL9607C memory diagnostic was not found')
    page = records['page_size']
    for item in records['reserved']:
        if item['start'] % page or item['end'] % page or (item['end'] - item['start']) // page != item['pages']:
            raise ValueError('reserved range size/alignment mismatch')
    intervals = sorted(records['reserved'], key=lambda item: item['start'])
    if any(a['end'] > b['start'] for a, b in zip(intervals, intervals[1:])):
        raise ValueError('overlapping live reserved ranges')
    counted = sum(item['pages'] for item in intervals)
    if counted != records['totals']['reserved'] or sum(records['owner_pages'].values()) != counted:
        raise ValueError('reserved-page totals do not reconcile')
    return records


def parse_boot(text):
    """Keep exact reservation ranges and their printed caller separately from
    nearby higher-level requests. The latter are explicitly labelled context.
    Merged/overlapping requests may share pages, so callers are never summed.
    """
    allocations, context = [], None
    request = re.compile(r'(memblock_[a-z_]+):\s+(\d+) bytes\b.*\s(\S+)$')
    reserve = re.compile(r'__memblock_reserve:\s+\[(?:0x)?([0-9a-f]+)-(?:0x)?([0-9a-f]+)\].*\bflags=([0-9a-f]+)\s+(\S+)', re.I)
    for number, raw in enumerate(text.splitlines(), 1):
        line = re.sub(r'\x1b\[[0-9;]*[A-Za-z]', '', raw).strip()
        match = request.search(line)
        if match:
            context = {'api': match[1], 'requested_bytes': int(match[2]), 'caller': match[3], 'line': number}
        match = reserve.search(line)
        if not match:
            continue
        start, end = int(match[1], 16), int(match[2], 16) + 1
        if end <= start:
            continue
        event = {'start': start, 'end': end, 'flags': int(match[3], 16), 'reservation_caller': match[4], 'line': number}
        if context and number - context['line'] <= 8 and context['requested_bytes'] == end - start:
            event['request_context'] = context.copy()
        allocations.append(event)
        context = None
    return allocations


def intersections(first, last, events):
    found = []
    for event in events:
        start, end = max(first, event['start']), min(last, event['end'])
        if start < end:
            found.append({**event, 'overlap_start': start, 'overlap_end': end, 'overlap_bytes': end - start})
    return found


def covered(first, last, intervals):
    position, amount = first, 0
    for start, end in sorted((max(first, a), min(last, b)) for a, b in intervals):
        if end <= position or start >= last:
            continue
        start = max(start, position)
        if end > start:
            amount += end - start
            position = end
    return amount


def static_symbols(text, objects, reserved):
    """Intersect ELF extents with live pages. Some BSS is freed after boot."""
    symbols = []
    for line in text.splitlines():
        fields = line.split()
        if len(fields) != 4:
            continue
        address, size, kind, name = fields
        if kind not in 'tTrRdDbB' or not re.fullmatch('[0-9a-fA-F]+', address + size):
            continue
        address, size = int(address, 16), int(size, 16)
        # This board's kernel uses the 32-bit MIPS KSEG0 direct map.
        if not 0x80000000 <= address < 0xa0000000 or not size:
            continue
        symbols.append({'name': name, 'start': address - 0x80000000,
                        'end': address - 0x80000000 + size, 'bytes': size, 'kind': kind})
    result = []
    for obj in objects:
        if obj['owner'] not in ('kernel-permanent', 'kernel-bss'):
            continue
        live = [(max(obj['start'], r['start']), min(obj['end'], r['end']))
                for r in reserved if r['owner'] == obj['owner']
                and r['end'] > obj['start'] and r['start'] < obj['end']]
        live_bytes = sum(end - start for start, end in live)
        matches, intervals = [], []
        for sym in symbols:
            if sym['end'] <= obj['start'] or sym['start'] >= obj['end']:
                continue
            pieces = [(max(a, sym['start']), min(b, sym['end'])) for a, b in live
                      if sym['start'] < b and a < sym['end']]
            if pieces:
                intervals.extend(pieces)
                matches.append({**sym, 'live_bytes': sum(b - a for a, b in pieces)})
        union = covered(obj['start'], obj['end'], intervals)
        extent = obj['end'] - obj['start']
        result.append({'owner': obj['owner'], 'object_bytes': extent,
                       'resident_bytes': live_bytes,
                       'nonresident_bytes': extent - live_bytes,
                       'symbol_union_bytes': union,
                       'padding_or_unsized_bytes': live_bytes - union,
                       'largest_symbols': sorted(matches, key=lambda sym: sym['live_bytes'], reverse=True)[:30]})
    return result


def build_report(diag, boot='', meminfo='', flags=None, endian='big', symbols=''):
    report = parse_diag(diag)
    events = parse_boot(boot)
    report['boot_reservation_events'] = len(events)
    if symbols:
        report['static_symbol_accounting'] = static_symbols(symbols, report['objects'], report['reserved'])
    page = report['page_size']
    totals = report['totals']
    report['reserved_bytes'] = totals['reserved'] * page
    report['managed_bytes'] = totals['managed'] * page
    report['accounting_ok'] = totals['valid'] == totals['reserved'] + totals['managed'] and totals['unaccounted'] == 0
    report['notes'] = ['Live PageReserved ranges are authoritative; memblock tables and boot events are evidence, not additive totals.',
                       'Boundary pages can contain multiple byte allocations; owner pages are assigned once by kernel precedence.',
                       'Nearby higher-level request contexts are labelled context, not asserted allocation stacks.']
    report['unattributed_ranges'] = []
    for item in report['reserved']:
        if item['owner'] != 'unattributed-boot-reservation':
            continue
        matches = intersections(item['start'], item['end'], events)
        # Page-round event bytes only to show which reserved pages they touch.
        page_intervals = [(event['start'] // page * page, (event['end'] + page - 1) // page * page) for event in matches]
        report['unattributed_ranges'].append({**item, 'allocation_evidence': matches,
            'pages_with_boot_evidence': covered(item['start'], item['end'], page_intervals) // page})
    parsed_meminfo = dict((name, int(value)) for name, value in re.findall(r'^(MemTotal|MemAvailable|Slab|SUnreclaim):\s+(\d+)\s+kB', meminfo, re.M))
    if parsed_meminfo:
        report['meminfo_KiB'] = parsed_meminfo
        if 'MemTotal' in parsed_meminfo:
            report['MemTotal_matches_managed'] = parsed_meminfo['MemTotal'] * 1024 == report['managed_bytes']
    if flags is not None:
        if len(flags) % 8 or len(flags) // 8 < totals['physical']:
            raise ValueError('truncated kpageflags snapshot')
        words = struct.iter_unpack('>Q' if endian == 'big' else '<Q', flags)
        actual = {index for index, (value,) in enumerate(words) if value & (1 << 32)}
        expected = {pfn for item in report['reserved'] for pfn in range(item['start'] // page, item['end'] // page)}
        report['kpageflags'] = {'reserved_pages': len(actual), 'matches': actual == expected,
                               'extra_pfns': sorted(actual - expected), 'missing_pfns': sorted(expected - actual)}
    return report


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--diag', required=True, type=Path)
    parser.add_argument('--boot-log', type=Path)
    parser.add_argument('--meminfo', type=Path)
    parser.add_argument('--kpageflags', type=Path)
    parser.add_argument('--symbols', type=Path, help='saved nm -S output from the matching vmlinux; physical direct-map conversion only')
    parser.add_argument('--endian', choices=['big', 'little'], default='big')
    parser.add_argument('--json', type=Path)
    args = parser.parse_args()
    report = build_report(args.diag.read_text(errors='replace'),
        args.boot_log.read_text(errors='replace') if args.boot_log else '',
        args.meminfo.read_text() if args.meminfo else '',
        args.kpageflags.read_bytes() if args.kpageflags else None, args.endian,
        args.symbols.read_text() if args.symbols else '')
    print(f"Physical pages: {report['totals']['physical']}; managed: {report['managed_bytes']//1024} KiB; live reserved: {report['reserved_bytes']//1024} KiB")
    print(f"Reconciliation: {'PASS' if report['accounting_ok'] else 'UNRESOLVED'}; residual pages: {report['totals']['unaccounted']}")
    for owner, pages in report['owner_pages'].items():
        print(f"  {owner}: {pages * report['page_size'] // 1024} KiB ({pages} pages)")
    for item in report['unattributed_ranges']:
        print(f"  unassigned 0x{item['start']:08x}..0x{item['end']:08x}: {item['pages']} pages; boot evidence covers {item['pages_with_boot_evidence']}")
        for event in item['allocation_evidence']:
            context = event.get('request_context')
            suffix = f"; preceding request caller={context['caller']}" if context else ''
            print(f"    0x{event['start']:08x}..0x{event['end']:08x}: reservation caller={event['reservation_caller']}{suffix}")
    if args.json:
        args.json.write_text(json.dumps(report, indent=2) + '\n')
    checks = [report['accounting_ok'], report.get('MemTotal_matches_managed', True), report.get('kpageflags', {}).get('matches', True)]
    return 0 if all(checks) else 1


if __name__ == '__main__':
    raise SystemExit(main())
