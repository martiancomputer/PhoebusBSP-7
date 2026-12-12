"""Read-only sample of meminfo, cache sizes and socket pressure over SSH."""
import argparse,json,time,subprocess
p=argparse.ArgumentParser()
p.add_argument('host')
p.add_argument('--port',type=int,default=20001)
p.add_argument('--identity')
p.add_argument('--phase',required=True)
p.add_argument('--samples',type=int,default=1)
p.add_argument('--allocations',action='store_true',help='Summarize allocation sites on a profiling boot')
args=p.parse_args()
ssh=['ssh','-o','BatchMode=yes','-o','ConnectTimeout=4','-p',str(args.port)]
if args.identity: ssh+=['-i',args.identity]
for i in range(args.samples):
    data=subprocess.check_output(ssh+[args.host,'cat /proc/meminfo /proc/slabinfo /proc/net/sockstat'],text=True,timeout=12)
    info,slab=data.split('slabinfo - version:',1)
    mem={line.split(':')[0]:int(line.split()[1]) for line in info.splitlines() if line.endswith('kB')}
    caches={}
    for line in slab.splitlines()[2:]:
        fields=line.split()
        if len(fields)<16 or fields[6]!=':':continue
        active,count,size=map(int,fields[1:4])
        caches[fields[0]]=dict(active=active,total=count,object_bytes=size,object_kib=count*size//1024,
                               estimated_kib=int(fields[5])*int(fields[14])*4)
    allocations=None
    if args.allocations:
        # No driver register files. Only read the kernel's own accounting on
        # explicitly instrumented boots. Avoid copying the entire list to RAM.
        stream=subprocess.Popen(ssh+['if [ -r /proc/allocinfo ]; then cat /proc/allocinfo; fi'],
                                stdout=subprocess.PIPE,text=True)
        import heapq
        def sites():
            for row in stream.stdout:
                fields=row.split()
                if len(fields)>=3 and fields[0].isdecimal() and fields[1].isdecimal():
                    yield (int(fields[0]),int(fields[1]),' '.join(fields[2:]))
        allocations=[dict(bytes=size,objects=count,site=site)
                     for size,count,site in heapq.nlargest(30,sites())]
        if stream.wait(timeout=12):raise SystemExit('allocation collection failed')
    print(json.dumps(dict(allocations=allocations,phase=args.phase,time=time.time(),memory=mem,caches=caches,
        sockets=slab.split('sockets:')[-1].strip().splitlines()[:6])),flush=True)
    if i+1<args.samples:time.sleep(2)
