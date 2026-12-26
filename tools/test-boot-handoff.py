#!/usr/bin/env python3
"""Run failure handoffs in the staged MIPS shells with inert console/mount stubs."""
from pathlib import Path
import ast,os,subprocess,sys

bsp=Path(__file__).resolve().parents[1]
stage=Path(sys.argv[1])
static=Path(sys.argv[2])
qemu=os.environ.get('QEMU_MIPS','qemu-mips')
packer=ast.parse((bsp/'tools/pack-ram-rootfs.py').read_text())
first=next(ast.literal_eval(n.value) for n in packer.body if isinstance(n,ast.Assign)
           and isinstance(n.targets[0],ast.Name) and n.targets[0].id=='init')
second=(stage/'init').read_text()
applets=subprocess.check_output([qemu,str(static),'--list'],text=True).splitlines()
assert {'setsid','mount','sleep','sh'} <= set(applets)

def run(bb,script,expected):
    # Stand in for the console shell returning immediately twice.
    script=script.replace('BB=/rescue/busybox','BB=stub')
    script=script.replace('bb=/rescue/busybox','bb=stub').replace('bb=/bin/busybox','bb=stub')
    script=script.replace('</dev/console >/dev/console 2>&1','')
    stub='''
count=0
stub() {
 case "$1" in
  mount) return 0 ;;
  setsid) count=$((count+1)); echo simulated-logout ;;
  sleep) if [ "$count" -ge 2 ]; then exit 77; fi ;;
  *) exit 88 ;;
 esac
}
'''
    r=subprocess.run([qemu,str(bb),'sh','-c',stub+script],text=True,
                     capture_output=True,timeout=6)
    assert r.returncode==77 and r.stdout.count('simulated-logout')==2 and expected in r.stdout,(r.returncode,r.stdout,r.stderr)
run(static,first.replace('if ! $BB mount -t squashfs','if ! false -t squashfs'),'mount failed')
run(static,first.replace('/init-stage2','/nonexistent-stage-two'),'handoff failed')
run(static,first[:first.index('[ -x /bin/sh ]')]+'exec /missing-interpreter','handoff failed')
pre=second[:second.index('# --- essential virtual filesystems')]
normal=stage/'bin/busybox'
run(normal,pre+'exec /missing-svscan','handoff failed')
run(normal,pre+second[second.index('[ -x /run/service/rc-bootstrap/run ]'):second.index('# --- hand PID 1')].replace('/run/service/','/nonexistent/'),'simulated-logout')
storage = second[second.index('if [ -e /etc/persistent-config-required ];'):second.index('/usr/libexec/boot-mark persistent-config-ready')]
assert storage.count('/etc/persistent-config-required') == 1
run(normal,pre+storage.replace('[ -e /etc/persistent-config-required ]','true').replace('/bin/sh /sbin/config-storage-init','false'),'configuration recovery failed')
args = second[second.index('IFS= read -r bootargs'):second.index('/usr/libexec/boot-mark runtime-mounts-ready')]
run(normal,pre+args.replace('/proc/cmdline','/missing-kernel-arguments'),'simulated-logout')
run(normal,pre+args.replace('< /proc/cmdline', "<<'END' || rescue\nquiet maintenance=1\nEND").replace('END || rescue','END'),'maintenance console')
# A successful restore must never enter the temporary-identity branch.
ok=storage.replace('[ -e /etc/persistent-config-required ]','true').replace('/bin/sh /sbin/config-storage-init','true')
ok=ok[:ok.index('\nelse\n')]+'\nelse\n exit 33\nfi\n'
subprocess.run([qemu,str(normal),'sh','-c',ok],check=True,timeout=6)
assert second.index('maintenance=1') < second.index('/sbin/config-storage-init') < second.index('compile_pid=')
print('PASS MIPS mount, missing stage, exec failures, scandir, config failure and repeated rescue logout')
