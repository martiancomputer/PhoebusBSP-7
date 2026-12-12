#!/usr/bin/env python3
"""Run the real bootstrap resolver setup under the restrictive provisioning mask."""
from pathlib import Path
import os,subprocess,tempfile
b=Path(__file__).resolve().parents[1]
s=(b/'sdk/rootfs/usr/libexec/persistent-config').read_text();s=s[s.index('mkdir -p /run/resolver'):s.index('for pair in')]
with tempfile.TemporaryDirectory() as d:
 p=Path(d);(p/'etc').mkdir();(p/'run').mkdir();(p/'etc/resolv.conf').write_text('nameserver 192.0.2.53\n')
 script=p/'setup';script.write_text('set -eu\numask 077\nbase='+str(p)+'\n'+s.replace('/run/resolver',str(p/'run/resolver')))
 subprocess.run(['sh',str(script)],check=True)
 assert (p/'run/resolver').stat().st_mode&0o777==0o755
 for name in ('resolv.conf','resolv.wan'):
  file=p/'run/resolver'/name;assert file.stat().st_mode&0o777==0o644
  assert (p/'etc'/name).is_symlink()
  assert (p/'etc'/name).resolve()==file
 print('PASS restrictive umask: resolver directory traversable, DNS files readable, volatile targets correctly linked')
