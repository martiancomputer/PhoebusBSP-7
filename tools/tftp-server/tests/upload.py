#!/usr/bin/env python3
"""WRQ regression: flush DATA #1 before advancing the ACK frontier."""
import os
from pathlib import Path
import socket
import struct
import subprocess
import tempfile
import time

server = os.environ['TFTP_TEST_SERVER']
with tempfile.TemporaryDirectory(prefix='tftp-upload-', dir='/dev/shm' if Path('/dev/shm').is_dir() else None) as td:
    root=Path(td); out=root/'uploads';out.mkdir()
    with socket.socket(socket.AF_INET,socket.SOCK_DGRAM) as probe:
        probe.bind(('127.0.0.1',0)); port=probe.getsockname()[1]
    proc=subprocess.Popen([server,'--root',str(root),'--write-root',str(out),
                           '--allow-write','--bind','127.0.0.1','--port',str(port),
                           '--max-window','4','--max-blksize','8192','--timeout','1','--quiet'],stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL)
    try:
        time.sleep(.15)
        for index,(size,blksize) in enumerate(((0,512),(511,512),(512,512),(1024,512),(1024*1024,1468),(20000,8192))):
            if index == 4:
                time.sleep(1.3)  # Let the four previous final-ACK linger slots expire.
            payload=bytes((i*37+11)%256 for i in range(size));name=f'upload-{size}.bin'
            with socket.socket(socket.AF_INET,socket.SOCK_DGRAM) as client:
                client.settimeout(3)
                request=b'\0\2'+name.encode()+b'\0octet\0blksize\0'+str(blksize).encode()+b'\0windowsize\x001\0'
                client.sendto(request,('127.0.0.1',port))
                reply,peer=client.recvfrom(4096); assert reply[:2]==b'\0\6',reply
                for off in range(0,len(payload)+1,blksize):
                    block=off//blksize+1;data=payload[off:off+blksize]
                    packet=struct.pack('!HH',3,block)+data
                    client.sendto(packet,peer)
                    ack,source=client.recvfrom(4096)
                    assert source==peer and ack==struct.pack('!HH',4,block),(size,block,ack)
                    if len(data)<blksize: break
                assert (out/name).read_bytes()==payload,(size,'data corrupted')
                # A lost final ACK must not append or republish the last block.
                client.sendto(packet,peer);ack,_=client.recvfrom(4096)
                assert ack==struct.pack('!HH',4,block)
                assert (out/name).read_bytes()==payload
        # The first published session must not close the next session's
        # reused upload descriptor when its final-ACK linger expires.
        time.sleep(1.3)
        with socket.socket(socket.AF_INET,socket.SOCK_DGRAM) as first, socket.socket(socket.AF_INET,socket.SOCK_DGRAM) as second:
            for sock in (first,second): sock.settimeout(4)
            first.sendto(b'\0\2linger-a.bin\0octet\0blksize\x00512\0timeout\x001\0',('127.0.0.1',port))
            response,a=first.recvfrom(4096);assert response[:2]==b'\0\6'
            first.sendto(struct.pack('!HH',3,1)+b'first',a)
            assert first.recvfrom(4096)[0]==struct.pack('!HH',4,1)
            second.sendto(b'\0\2linger-b.bin\0octet\0blksize\x00512\0timeout\x003\0',('127.0.0.1',port))
            response,b=second.recvfrom(4096);assert response[:2]==b'\0\6'
            second.sendto(struct.pack('!HH',3,1)+b'x'*512,b)
            assert second.recvfrom(4096)[0]==struct.pack('!HH',4,1)
            time.sleep(1.4)
            second.sendto(struct.pack('!HH',3,2)+b'tail',b)
            assert second.recvfrom(4096)[0]==struct.pack('!HH',4,2)
            assert (out/'linger-b.bin').read_bytes()==b'x'*512+b'tail'
        print('PASS published upload linger cannot close the next upload descriptor')
        print('PASS WRQ 512/1468/8192-byte blocks, empty/exact/1 MiB uploads, integrity and final retry')
    finally:
        proc.terminate();proc.wait(timeout=5)
