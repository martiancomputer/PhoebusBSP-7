#!/usr/bin/env python3
"""Compile the actual 5 GHz queue functions with simulated hardware on the host.

Pass a Linux source tree from before the network trial. No router required.
"""
import argparse
import re
import subprocess
import tempfile
from pathlib import Path

BSP = Path(__file__).resolve().parents[1]
fixtures = BSP / 'tools/tests/net-trial'
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('baseline', type=Path)
args = parser.parse_args()
g6 = Path('drivers/net/wireless/realtek/g6_wifi_driver')
src = args.baseline / g6


def section(path, begin, end):
    text = path.read_text(encoding='latin1')
    start = text.index(begin)
    return text[start:text.index(end, start)]


def run(name, *flags):
    exe = tmp / name
    subprocess.run(['cc', '-std=gnu11', '-O1', '-fsanitize=address,undefined',
                    '-fno-omit-frame-pointer', '-I', str(tmp), *flags,
                    str(fixtures / (name + '.c')), '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True)


with tempfile.TemporaryDirectory() as work:
    tmp = Path(work)
    for patch in sorted((BSP / 'patches').glob('rtl8832br-*.patch')):
        for filename in re.findall(rb'^--- a/(.+)$', patch.read_bytes(), re.M):
            rel = Path(filename.decode())
            assert rel.is_relative_to(g6) and '..' not in rel.parts
            (tmp / rel).parent.mkdir(parents=True, exist_ok=True)
            (tmp / rel).write_bytes((args.baseline / rel).read_bytes())
        subprocess.run(['patch', '-s', '--batch', '--fuzz=0', '-p1', '-d', work],
                       input=patch.read_bytes(), check=True)
    trial = tmp / g6
    for source, start, flags in ((src, 'swq_set_timeout_time', ['-DBEFORE']),
                                 (trial, 'arm', [])):
        limits = section(src/'include/rtw_xmit_shortcut.h', '#define HW_TIMER_TOL', '#define N_TIMEOUT')
        code = section(source/'core/rtw_xmit_shortcut.c', 'static void txsc_amsdu_' + start + '(',
                       'void rtw_txsc_amsdu_timeout_init(')
        (tmp / 'timer-source.h').write_text(limits + code)
        run('timeout', *flags)
    rates = section(src/'phl/rtw_general_def.h', 'enum rtw_data_rate {', '};') + '};\n'
    count = section(src/'include/sta_info.h', '#define TX_RETRY_RECENT_CNT', '\n')
    selector = section(trial/'core/rtw_ap.c', 'static u8 sta_amsdu_num_by_rate(', 'void sta_dynamic_control(')
    (tmp / 'rate-source.h').write_text(rates + count + '\n' + selector)
    run('rate')
    config = next(src.rglob('mips_pon/rtw_pltfm_postconf.h'))
    limit = section(config, '#define VW_SWQ_SKB_NR', '\n')
    queue = section(trial/'os_dep/linux/xmit_linux.c', 'bool vw_skb_enq(',
                    '#else /* !CONFIG_SWQ_SKB_ARRAY */')
    (tmp / 'queue-source.h').write_text(limit + '\n' + queue)
    run('queue')
