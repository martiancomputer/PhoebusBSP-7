#!/usr/bin/env python3
"""Measure one Wi-Fi path to a wired LAN iperf3 server. Emit anonymous CSV.

Run once near the AP and again in each room using the same client and band.
Each run makes one TCP transfer. Use --reverse for AP-to-client traffic.
Ping samples cover the same path and run only for the duration of the trial.
"""
import argparse
import csv
import ipaddress
import json
import math
import os
import re
import statistics
import subprocess
import sys


def command(*args, timeout=6):
    return subprocess.check_output(args, text=True, timeout=timeout)


def radio(interface):
    lines = command('iw', 'dev', interface, 'station', 'dump')
    if len(re.findall('^Station ', lines, re.M)) != 1:
        raise SystemExit('Use a client Wi-Fi interface connected to exactly one AP')
    fields = {}
    for line in lines.splitlines():
        name, _, value = line.strip().partition(':')
        if name in ('signal','tx packets','tx retries','tx failed','rx packets',
                    'rx bitrate','tx bitrate'):
            fields[name] = value.strip()
    return fields


def delta(start, end, name):
    if name in start and name in end:
        diff = int(end[name]) - int(start[name])
        if diff >= 0:
            return diff
    return None


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('interface')
    parser.add_argument('server', type=ipaddress.IPv4Address)
    parser.add_argument('-p','--port', type=int, default=5201)
    parser.add_argument('-t','--seconds', type=int, default=15)
    parser.add_argument('-R','--reverse', action='store_true')
    parser.add_argument('--pace-mbps', type=int, default=0,
                        help='Optional per-socket TCP pacing. Zero measures uncapped throughput.')
    args = parser.parse_args()
    if not (3 <= args.seconds <= 120 and 1 <= args.port <= 65535 and args.pace_mbps >= 0):
        parser.error('Invalid duration, port or pacing rate')
    os.environ['LC_ALL'] = 'C'
    address = str(args.server)
    route = json.loads(command('ip','-j','route','get',address))[0]
    if route.get('dev') != args.interface or route.get('gateway'):
        parser.error('Use an on-link server reached directly via the chosen Wi-Fi interface')
    iperf = ['iperf3','-c',address,'-B',route['prefsrc'],'-p',str(args.port),
             '-t',str(args.seconds),'-J']
    if args.reverse:
        iperf.append('-R')
    if args.pace_mbps:
        iperf.extend(['--fq-rate',str(args.pace_mbps)+'M'])
    before = radio(args.interface)
    count = args.seconds*5
    with subprocess.Popen(['ping','-n','-i','0.2','-W','1','-c',str(count),address],
                          text=True, stdout=subprocess.PIPE) as ping:
        try:
            result = json.loads(command(*iperf, timeout=args.seconds+12))['end']
            replies = ping.communicate(timeout=3)[0]
        finally:
            if ping.poll() is None:
                ping.kill()
    after = radio(args.interface)
    rtts = sorted(float(v) for v in re.findall(r'time=([\d.]+) ms', replies))
    rate = after.get('rx bitrate' if args.reverse else 'tx bitrate','')
    stream = re.search(r'\bNSS\s+(\d+)', rate)
    row = {
        'direction':'download' if args.reverse else 'upload',
        'seconds':args.seconds, 'pace_mbps':args.pace_mbps,
        'receive_mbps':round(result['sum_received']['bits_per_second']/1e6,2),
        'tcp_retransmits':result['sum_sent'].get('retransmits'),
        'echo_replies':len(rtts), 'echo_sent':count,
        'median_ms':statistics.median(rtts) if rtts else None,
        'p95_ms':rtts[math.ceil(.95*len(rtts))-1] if rtts else None,
        'peak_ms':max(rtts,default=None),
        'start_dbm':before.get('signal','').partition(' ')[0],
        'end_dbm':after.get('signal','').partition(' ')[0],
        'end_phy_mbps':rate.partition(' ')[0],
        'end_nss':stream[1] if stream else None,
    }
    for field in ('tx packets','tx retries','tx failed','rx packets'):
        row['client_'+field.replace(' ','_')] = delta(before, after, field)
    writer = csv.DictWriter(sys.stdout,fieldnames=row)
    writer.writeheader()
    writer.writerow(row)


if __name__ == '__main__':
    main()
