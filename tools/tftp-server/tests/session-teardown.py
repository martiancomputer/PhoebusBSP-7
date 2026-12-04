#!/usr/bin/env python3
"""Real UDP regression: last-session reap, consecutive and concurrent RRQs."""
import os
from pathlib import Path
import socket
import struct
import subprocess
import tempfile
import time
import sys

server = os.environ['TFTP_TEST_SERVER']
with tempfile.TemporaryDirectory(prefix='tftp-teardown-') as directory:
    payload = bytes(range(256)) * 5 + b'end'
    Path(directory, 'payload').write_bytes(payload)
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as reserve:
        reserve.bind(('127.0.0.1', 0))
        port = reserve.getsockname()[1]
    with tempfile.TemporaryFile() as log:
        process = subprocess.Popen([server, '--root', directory, '--port', str(port),
                                    '--timeout', '1', '--verbose'], stdout=log, stderr=log)
        def transfer():
            with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as client:
                client.settimeout(2)
                client.sendto(b'\0\1payload\0octet\0', ('127.0.0.1', port))
                out = bytearray()
                block = 1
                while True:
                    packet, peer = client.recvfrom(2048)
                    assert packet[:4] == struct.pack('!HH', 3, block), packet[:4]
                    out.extend(packet[4:])
                    client.sendto(struct.pack('!HH', 4, block), peer)
                    if len(packet) < 516:
                        break
                    block += 1
                assert out == payload
        try:
            time.sleep(.15)
            for _ in range(30):
                transfer()
                time.sleep(.01)
                assert process.poll() is None, 'server died after completed transfer'
            import concurrent.futures
            # Stay below the deliberate four-sessions-per-IP admission cap.
            with concurrent.futures.ThreadPoolExecutor(max_workers=2) as pool:
                list(pool.map(lambda _: transfer(), range(40)))
            # Force an early failure/reap alongside a valid following session.
            with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as client:
                client.settimeout(2)
                client.sendto(b'\0\1payload\0octet\0', ('127.0.0.1', port))
                _, peer = client.recvfrom(2048)
                client.sendto(b'\0\5\0\0cancel\0', peer)
            time.sleep(.05)
            transfer()
            assert process.poll() is None
        except BaseException:
            log.seek(0)
            print(log.read().decode(errors='replace')[-12000:], file=sys.stderr)
            raise
        finally:
            if process.poll() is None:
                process.terminate()
            process.wait(timeout=5)
            log.seek(0)
            text = log.read().decode(errors='replace')
            assert process.returncode == 0, text[-10000:]
            assert 'AddressSanitizer' not in text and 'runtime error:' not in text, text[-10000:]
    print('PASS 512-byte/window-1 consecutive transfers, concurrent teardown and cancellation')
