#!/usr/bin/env python3
"""Send one serial keystroke when the stock U-Boot countdown appears."""
import argparse
import os
import select
import sys
import termios
import time
import tty


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("device")
    parser.add_argument("--timeout", type=float, default=120)
    args = parser.parse_args()
    if args.timeout <= 0:
        parser.error("--timeout must be positive")

    fd = os.open(args.device, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
    try:
        termios.tcflush(fd, termios.TCIFLUSH)
        previous = termios.tcgetattr(fd)
        tty.setraw(fd, termios.TCSANOW)
        settings = termios.tcgetattr(fd)
        settings[2] |= termios.CLOCAL | termios.CREAD
        settings[4] = settings[5] = termios.B115200
        termios.tcsetattr(fd, termios.TCSANOW, settings)
        try:
            banner = b"Hit any key to stop autoboot:"
            prompt = b"Phoebus#"
            tail = b""
            sent = False
            deadline = time.monotonic() + args.timeout
            print("Armed. Power-cycle the router.", file=sys.stderr, flush=True)
            while (remaining := deadline - time.monotonic()) > 0:
                if not select.select([fd], [], [], remaining)[0]:
                    break
                chunk = os.read(fd, 4096)
                if not chunk:
                    raise OSError("serial device disconnected")
                data = tail + chunk
                if not sent and banner in data:
                    os.write(fd, b" ")
                    sent = True
                if sent and prompt in data:
                    print("Autoboot stopped at Phoebus#.")
                    return 0
                tail = data[-(max(len(banner), len(prompt)) - 1):]
            print("Timed out waiting for " + ("the U-Boot prompt." if sent else "the autoboot banner."), file=sys.stderr)
            return 1
        finally:
            termios.tcsetattr(fd, termios.TCSANOW, previous)
    finally:
        os.close(fd)


if __name__ == "__main__":
    try:
        sys.exit(main())
    except OSError as error:
        sys.exit(f"Serial error: {error}")
