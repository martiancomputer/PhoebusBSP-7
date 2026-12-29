#!/usr/bin/env python3
"""Replay partial writes, a rotated log, a kernel failure and a reboot off-device."""
from pathlib import Path
import datetime as dt
import gzip
import json
import os
import runpy
import tempfile

update = runpy.run_path(str(Path(__file__).with_name('phoebus-watch.py')))['update']
os.umask(0o077)
base = dt.datetime.fromisoformat('2026-01-01T05:00:00+05:30').timestamp()


def row(second, **fields):
    timestamp = dt.datetime.fromtimestamp(base + second, dt.timezone.utc).isoformat()
    return json.dumps(dict(received_utc=timestamp, **fields)) + '\n'


with tempfile.TemporaryDirectory() as folder:
    root = Path(folder)
    watch = root / 'watch'
    kernel = root / 'kernel.jsonl'
    rx = root / 'receiver.jsonl'
    tele = root / 'telemetry.jsonl'
    original = '0' * 8 + '-1111-2222-3333-' + '4' * 12
    new = '1' + original[1:]
    rx.write_text(row(0, event='sender_status', seconds_since_router_packet=1))
    tele.write_text(row(1, message='phoebus-clock: up=15 boot=' + original + ' cpuinfo_cur_freq=900000') +
                    row(2, message='phoebus-temp: up=16 millidegrees_C=55800') +
                    row(3, message='phoebus-health: up=17 ct=7/100 MemAvailable:=77000'))
    partial = row(6, message='boot=' + original + ' record=7 lost=0 4,7,0,-;Oops[#1]:')
    kernel.write_text(partial[:15])
    update(root, base + 5)
    assert not list(watch.glob('event-*'))
    with kernel.open('a') as output:
        output.write(partial[15:])
    kernel.rename(root / 'kernel.jsonl.1')
    kernel.write_text(row(7, message='boot=' + original + ' record=8 lost=0 4,8,1,-;rtl-fault cpu=3') +
                      row(8, message='boot=' + original + ' record=9 lost=1 4,9,1,-;Call Trace:'))
    with rx.open('a') as output:
        output.write(row(15, event='collector_link', carrier='0'))
        output.write(row(70, event='sender_status', seconds_since_router_packet=60))
    update(root, base + 75)
    with kernel.open('a') as output:
        output.write(row(80, message='boot=' + new + ' record=1 lost=0 4,1,1,-;Linux version test'))
    update(root, base + 82)
    update(root, base + 83)
    with rx.open('a') as output:
        output.write(row(307, event='sender_status', seconds_since_router_packet=1))
    update(root, base + 310)
    event, = watch.glob('event-*')
    details = json.loads((event / 'summary.json').read_text())
    triggers = [r['trigger'] for r in details['causes']]
    assert triggers == ['CPU fault','kernel gap','collector carrier lost','router stream silent','boot ID changed'],triggers
    assert details['complete'] and details['counts']['kernel'] == 4
    assert details['prior']['temp']['millidegrees_C'] == '55800'
    assert details['prior']['health']['MemAvailable'] == '77000'
    assert details['prior']['clock']['cpuinfo_cur_freq'] == '900000'
    assert len(gzip.open(event / 'kernel.jsonl.gz').readlines()) == 4
    day, = watch.glob('*.morning.jsonl')
    assert original not in day.read_text() and day.read_text().count('boot ID changed') == 1
    update(root, base + 420)
    assert json.loads((watch / 'state.json').read_text())['offline']
    print('PASS morning window, tail completion, rotation, prior samples, duplicate suppression, gap, boot and offline transitions')

with tempfile.TemporaryDirectory() as folder:
    root = Path(folder)
    watch = root/'watch'
    k = root/'kernel.jsonl'
    prefix = 'boot=' + original + ' record=2 offset=0 total=100 lost=0 6,2,1,-;rtl-diag event='
    k.write_text(row(0, message=prefix+'boot marker_valid=1 marker=0000000d reserved=1 previous=0') +
                 row(1, message=prefix+'online mhz=900 seq=24') +
                 row(2, message=prefix+'miss missing=8 streak=1') +
                 row(3, message=prefix+'recovered missing=0'))
    update(root,base+4)
    assert not list(watch.glob('event-*'))
    assert json.loads((watch/'state.json').read_text())['rtl_online']['mhz']=='900'
    with k.open('a') as f:
        f.write(row(10, message=prefix+'stall missing=8 streak=2 seq=32') +
                row(11, message=prefix+'progress seq=32 cpu=3 cs=24 arms=43 irq=42 done=41') +
                row(12, message=prefix+'leader-late missing=1') +
                row(13, message=prefix+'null-handler cpu=2') +
                row(14, message=prefix+'retained reason=5 epc=feedbeef'))
    update(root,base+16)
    incident, = watch.glob('event-*/summary.json')
    detail=json.loads(incident.read_text())
    assert len(detail['causes'])==4 and detail['diagnostics'][1]['done']=='41'
    assert detail['causes'][0]['missing']=='8' and 'feedbeef' not in incident.read_text()
    print('PASS boot marker, transient miss, stalled VPE, progress, coordinator, handler and retained fault')
