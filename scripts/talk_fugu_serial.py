#!/usr/bin/env python3
"""
Send a shell command to Nexus Player over its USB CDC-ACM serial gadget (/dev/cu.usbmodem*)
and print the output cleanly using standard library termios/select (no pyserial needed).
"""
import glob
import os
import select
import sys
import termios
import time

def open_serial(path: str) -> int:
    fd = os.open(path, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
    attrs = termios.tcgetattr(fd)
    # Raw 115200 8N1
    attrs[0] = 0  # iflag
    attrs[1] = 0  # oflag
    attrs[2] = termios.CS8 | termios.CREAD | termios.CLOCAL  # cflag
    attrs[3] = 0  # lflag
    attrs[4] = termios.B115200
    attrs[5] = termios.B115200
    termios.tcsetattr(fd, termios.TCSANOW, attrs)
    return fd

def main():
    cmd = sys.argv[1] if len(sys.argv) > 1 else "uname -a; cat /tmp/fugu-report.txt"
    devs = sorted(glob.glob("/dev/cu.usbmodem*"))
    if not devs:
        print("ERROR: No /dev/cu.usbmodem* device found on macOS!", file=sys.stderr)
        sys.exit(1)
    dev = devs[-1]
    print(f"[SERIAL] Connected to {dev}", file=sys.stderr)
    fd = open_serial(dev)
    try:
        # Flush stale input
        while select.select([fd], [], [], 0.05)[0]:
            os.read(fd, 4096)

        marker = f"__END_{int(time.time() * 1000)}__"
        payload = f"\n({cmd}); echo {marker}\n".encode("utf-8")
        os.write(fd, payload)

        buf = b""
        deadline = time.time() + 15.0
        while time.time() < deadline:
            r, _, _ = select.select([fd], [], [], 0.2)
            if r:
                chunk = os.read(fd, 4096)
                if chunk:
                    buf += chunk
                    if (marker + "\n").encode() in buf or (marker + "\r\n").encode() in buf:
                        # make sure it's the echoed output line, not the command echo
                        if buf.count(marker.encode()) >= 2 or b"\n" + marker.encode() in buf:
                            break
        text = buf.decode("utf-8", errors="replace")
        print(text)
    finally:
        os.close(fd)

if __name__ == "__main__":
    main()
