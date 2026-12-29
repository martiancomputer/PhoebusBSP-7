#!/usr/bin/env python3
"""Summarize existing receiver streams and retain incident evidence locally.

Run alongside the receiver's existing incident job. No client requests, router
credentials, new listeners or dependencies. Timestamps come from the collector.
"""
import argparse
import datetime as dt
import fcntl
import gzip
import hashlib
import json
import os
from pathlib import Path
import re
import tempfile
import time

UTC = dt.timezone.utc
IST = dt.timezone(dt.timedelta(hours=5, minutes=30))
STREAMS = ('receiver', 'kernel', 'syslog', 'telemetry', 'netconsole')
FAULTS = (
    ('CPU fault', r'\brtl-fault\b|\bOops(?:\[|:)|Unable to handle kernel|Kernel panic|Fatal exception|kernel BUG at|BUG: Bad page'),
    ('stall', r'hard LOCKUP|soft lockup|rcu:.*(?:stall|starved)|watchdog: BUG|blocked for more than \d+ seconds'),
    ('out of memory', r'out of memory:|oom-kill:|invoked oom-killer'),
    ('storage fault', r'UBIFS error|ubi\d+ error:|uncorrectable ECC|I/O error, dev|switched to read-only mode'),
    ('driver warning', r'WARNING: CPU:|NETDEV WATCHDOG|transmit queue .*timed out'),
    ('restart message', r'(?:reboot: )?Restarting system|Rebooting in \d+ seconds|Power down$'),
)
FAULTS = [(name, re.compile(expr, re.I)) for name, expr in FAULTS]
BOOT = re.compile(r'\bboot(?:_id)?=([0-9a-f-]{36})(?:\s|$)')
TELEM = re.compile(r'\bphoebus-(clock|health|temp|boot|vm|pressure|slab|softnet|irq|ctstat|watch)(?:\[\d+\])?:\s*(.*)')
# The narrow morning window gets an independent, searchable timeline, including
# quiet days. Keep the same compact metrics at other hours for comparison.
WINDOW = (4 * 60 + 30, 6 * 60 + 45)
BEFORE, AFTER = 600, 300


def stamp(t):
    return dt.datetime.fromtimestamp(t, IST).isoformat(timespec='milliseconds')


def atomic(path, data):
    fd, tmp = tempfile.mkstemp(dir=path.parent)
    try:
        with os.fdopen(fd, 'w') as f:
            json.dump(data, f, separators=(',', ':'))
            f.flush()
            os.fsync(f.fileno())
        os.replace(tmp, path)
    finally:
        Path(tmp).unlink(missing_ok=True)


def records(root, channel, since, offsets=None):
    # Retain a cursor by inode, including when rotating a still-open file.
    paths = sorted(root.glob(channel + '.jsonl*'),
                   key=lambda p: int(p.suffix[1:]) if p.suffix[1:].isdigit() else 0,
                   reverse=True)
    seen = set()
    for path in paths:
        try:
            f = path.open('rb')
        except FileNotFoundError:
            continue
        with f:
            stat = os.fstat(f.fileno())
            key = f'{channel}/{stat.st_ino}'
            if key in seen or stat.st_mtime < since:
                continue
            seen.add(key)
            if offsets is not None:
                pos = offsets.get(key, 0)
                if 0 <= pos <= stat.st_size:
                    f.seek(pos)
            while f.tell() < stat.st_size:
                line = f.readline()
                if not line.endswith(b'\n'):
                    break
                if offsets is not None:
                    offsets[key] = f.tell()
                try:
                    row = json.loads(line)
                    t = dt.datetime.fromisoformat(row['received_utc']).timestamp()
                except (KeyError, TypeError, ValueError):
                    continue
                if t >= since:
                    yield t, row, line
    if offsets is not None:
        for key in list(offsets):
            if key.startswith(channel + '/') and key not in seen:
                del offsets[key]


def unpack(channel, row):
    msg = row.get('message', '')
    if channel == 'receiver':
        return row.get('event', ''), {k: row[k] for k in (
            'carrier', 'operstate', 'seconds_since_router_packet',
            'received_datagrams', 'rejected_source_datagrams') if k in row}
    if channel == 'telemetry':
        m = TELEM.search(msg)
        if not m:
            return '', {}
        tag, body = m.groups()
        if tag == 'watch':
            return tag, {'marker': body[:48]} if re.fullmatch(r'[a-zA-Z0-9_-]{1,48}', body) else {}
        if tag in ('clock', 'health', 'temp', 'boot'):
            return tag, dict(re.findall(r'\b(\w+):?=([a-zA-Z0-9.+/_-]+)', body))
        if tag == 'irq' and not re.match(r'\s*(ERR|IPI|LOC|[0-9]+):', body):
            return '', {}
        return tag, {'sample': body.strip()[:228]}
    # Only the independent kernel stream can declare an RTL event. Ignore
    # syslog copies and keep addresses out of the searchable timeline.
    if channel in ('kernel', 'netconsole'):
        diag = re.search(r'(?:^|;)rtl-diag event=([a-z-]+)\b(.*)', msg)
        if diag:
            kind, fields = diag.groups()
            allowed = {'seq','reason','cpu','ms','mhz','missing','streak','beat_ms',
                       'beats','cs','arms','irq','done','delta','irq_j','arm_j',
                       'null','marker_valid','marker','reserved','previous','exception'}
            values = {k: v for k,v in re.findall(r'\b(\w+)=([0-9a-f]{1,10})\b',fields)
                      if k in allowed}
            return 'rtl-diag', dict(kind=kind, **values)
    if channel in ('kernel', 'netconsole', 'syslog'):
        for kind, expr in FAULTS:
            if expr.search(msg):
                return 'fault', {'kind': kind, 'stream': channel}
        if re.search(r'\b(?:epc|ra|Cause|BadVA)\s*:|Call Trace:|\[<[a-fA-F0-9]{8,16}>\]', msg):
            return 'trace', {'stream': channel}
        if re.search(r'Linux version |startup: (?:system-ready|forwarding-ready|wan-lease-ready)', msg):
            return 'startup', {'stream': channel}
    return '', {}


def archive(root, directory, start, end):
    directory.mkdir(mode=0o700, exist_ok=True)
    counts = {}
    for stream in STREAMS:
        target = directory / (stream + '.jsonl.gz')
        tmp = target.with_suffix('.part')
        count = 0
        with gzip.open(tmp, 'wb', compresslevel=1) as out:
            for t, _, line in records(root, stream, start):
                if t > end:
                    break
                out.write(line)
                count += 1
        tmp.replace(target)
        counts[stream] = count
    return counts


def update(root, now):
    watch = root/'watch'
    watch.mkdir(mode=0o700, exist_ok=True)
    lock = (watch/'lock').open('a')
    try:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
    except BlockingIOError:
        lock.close()
        return
    with lock:
        statefile = watch/'state.json'
        state = json.loads(statefile.read_text()) if statefile.exists() else {}
        since = max(now - 3600, min(now - 180, state.get('last_run', now - 180)))
        offsets = state.setdefault('offsets', {})
        events = []
        observed_boot = {}
        for channel in STREAMS:
            for t, row, _ in records(root, channel, since, offsets):
                tag, info = unpack(channel, row)
                msg = row.get('message', '')
                if channel in ('telemetry', 'kernel') and (m := BOOT.search(msg)):
                    boot = hashlib.sha256(m[1].encode()).hexdigest()[:12]
                    if boot != observed_boot.get(channel):
                        events.append((t, 'boot', {'id':boot}))
                        observed_boot[channel] = boot
                if channel == 'kernel':
                    loss = re.search(r'\blost=([1-9]\d*)\b', msg)
                    if loss:
                        events.append((t, 'kernel gap', {'lost':int(loss[1])}))
                if tag and tag != 'boot':
                    info.pop('boot', None)
                    events.append((t, tag, info))
        state.setdefault('last_status', now)
        recent = max((t for t, tag, _ in events if tag == 'sender_status'), default=state['last_status'])
        if now - recent > 95:
            events.append((now, 'receiver offline', {}))
        pending = state.get('pending')
        new = False
        for t, tag, data in sorted(events, key=lambda event:event[0]):
            trigger = ''
            if tag == 'boot':
                if data['id'] in (state.get('boot'), state.get('prior_boot')):
                    continue
                if state.get('boot'):
                    trigger = 'boot ID changed'
                state['prior_boot'] = state.get('boot')
                state['boot'] = data['id']
                state.pop('rtl_boot', None)
                state.pop('rtl_online', None)
            elif tag == 'rtl-diag':
                kind = data['kind']
                if kind in ('boot', 'online'):
                    state['rtl_' + kind] = dict(data, observed=stamp(t))
                if kind in ('stall','leader-late','null-handler','retained'):
                    trigger = 'watchdog ' + kind
                elif kind == 'previous' and data.get('reason') in ('5','6'):
                    trigger = 'retained CPU fault'
            elif tag == 'fault':
                trigger = data['kind']
            elif tag == 'collector_link':
                trigger = 'collector carrier lost' if str(data.get('carrier')) == '0' else ''
            elif tag == 'sender_status':
                state['last_status'] = t
                age = data.get('seconds_since_router_packet')
                silent = age is None or age >= 45
                if silent and not state.get('silent'):
                    trigger = 'router stream silent'
                state['silent'] = silent
                state['offline'] = False
            elif tag == 'receiver offline' and not state.get('offline'):
                trigger = tag
                state['offline'] = True
            elif tag in ('clock','health','temp'):
                state[tag] = dict(data, observed=stamp(t))
            elif tag == 'kernel gap':
                trigger = tag
            local = dt.datetime.fromtimestamp(t, IST)
            morning = WINDOW[0] <= local.hour * 60 + local.minute < WINDOW[1]
            record = dict(time=stamp(t), event=tag, boot=state.get('boot'), **data)
            if trigger:
                record['trigger'] = trigger
                if not pending:
                    pending = {'time': t, 'initial':stamp(t), 'causes':[],
                               'prior':{k:state.get(k) for k in ('boot','clock','health','temp')}}
                    if tag=='boot':
                        pending['prior']['boot']=state.get('prior_boot')
                    new = True
                if trigger not in (e['trigger'] for e in pending['causes']):
                    pending['causes'].append(record)
            if tag == 'boot':
                for field in ('clock', 'health', 'temp'):
                    if state.get(field, {}).get('observed', '') < stamp(t):
                        state.pop(field, None)
            if pending and tag=='rtl-diag':
                history = pending.setdefault('diagnostics', [])
                if len(history) < 96:
                    history.append(record)
            if not morning and tag in ('irq','vm','ctstat','pressure','slab','softnet'):
                continue
            file = watch/(local.strftime('%Y-%m-%d')+('.morning' if morning else '.day')+'.jsonl')
            with file.open('a') as stream:
                print(json.dumps(record,separators=(',',':')),file=stream)
        if pending:
            when=pending['time']
            directory=watch/dt.datetime.fromtimestamp(when, IST).strftime('event-%Y%m%d-%H%M%S')
            finished=now>=when+AFTER
            if new or finished:
                pending['counts']=archive(root,directory,when-BEFORE,when+AFTER)
            pending['complete']=finished
            atomic(directory/'summary.json',pending)
            if finished:
                pending=None
        state.update(pending=pending,last_run=now)
        atomic(statefile,state)
        # Only expire our own bounded summaries. Never prune the raw receiver
        # logs or pre-existing incident archives.
        for file in watch.glob('????-??-??.*.jsonl'):
            if file.stat().st_mtime < now-21*86400:
                file.unlink()
        for event in sorted(watch.glob('event-????????-??????'))[:-24]:
            metadata = event/'summary.json'
            if metadata.is_file() and json.loads(metadata.read_text()).get('complete'):
                for stream in STREAMS:
                    (event/(stream+'.jsonl.gz')).unlink(missing_ok=True)
                metadata.unlink()
                if not any(event.iterdir()):
                    event.rmdir()


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--directory', type=Path, default=Path.home()/'.local/state/phoebus-logs')
    args = parser.parse_args()
    os.umask(0o077)
    update(args.directory, time.time())
