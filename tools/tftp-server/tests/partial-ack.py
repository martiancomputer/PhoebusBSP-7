#!/usr/bin/env python3
"""Exercise recovery from loss of block 135 in a 256-block burst."""
import hashlib
import os
import sys
import pathlib
import socket
import struct
import subprocess
import tempfile
import time

server = pathlib.Path(os.environ.get('TFTP_TEST_SERVER', pathlib.Path(__file__).resolve().parents[1] / 'tftp-server'))
with tempfile.TemporaryDirectory() as directory:
    payload = bytes(range(256)) * 1600
    pathlib.Path(directory, 'payload').write_bytes(payload)
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as reserve:
        reserve.bind(('127.0.0.1', 0))
        port = reserve.getsockname()[1]
    environment = os.environ.copy()
    if len(sys.argv) > 1:
        environment["LD_PRELOAD"] = str(pathlib.Path(sys.argv[1]).resolve())
    process = subprocess.Popen([str(server), '--root', directory,
                               '--port', str(port), '--max-window', '256'],
                              stdout=subprocess.DEVNULL, env=environment)
    try:
        time.sleep(.1)
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as client:
            client.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 4*1024*1024)
            client.settimeout(2)
            client.sendto(b'\0\1payload\0octet\0blksize\000512\0windowsize\000256\0',
                          ('127.0.0.1', port))
            reply, peer = client.recvfrom(2048)
            assert reply[:2] == b'\0\6'
            client.sendto(b'\0\4\0\0', peer)
            result = bytearray()
            for block in range(1, 257):
                packet, sender = client.recvfrom(2048)
                assert sender == peer
                assert packet[:4] == struct.pack('!HH', 3, block)
                if block <= 134:
                    result.extend(packet[4:])
            # An ACK for unsent data must not advance the sender.
            client.sendto(struct.pack('!HH', 4, 600), peer)
            client.sendto(struct.pack('!HH', 4, 134), peer)
            # A duplicate cumulative ACK must not restart the burst.
            client.sendto(struct.pack('!HH', 4, 134), peer)
            expected = 135
            while True:
                packet, sender = client.recvfrom(2048)
                block = struct.unpack('!H', packet[2:4])[0]
                if block < expected:
                    continue
                assert block == expected, (block, expected)
                result.extend(packet[4:])
                expected += 1
                if block == 390 or len(packet) < 516:
                    client.sendto(struct.pack('!HH', 4, block), peer)
                if len(packet) < 516:
                    break
                if block > 390 and (block-390) % 256 == 0:
                    client.sendto(struct.pack('!HH', 4, block), peer)
            assert hashlib.sha256(result).digest() == hashlib.sha256(payload).digest()
        print('PASS partial ACK 134 recovers block 135 and complete payload')
    finally:
        process.terminate()
        process.wait()
