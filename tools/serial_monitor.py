#!/usr/bin/env python3
#======================================================================
# Copyright (c) 2026 IntelPro Technology Co., Ltd.
# All rights reserved.
#
# This software and associated documentation files (the "Software") are
# proprietary and confidential to IntelPro Technology Co., Ltd..
#
# Access to and use of this Software is limited exclusively to authorized 
# customers and partners of IntelPro Technology Co., Ltd. who have entered into a 
# valid license or non-disclosure agreement.
#
# Unauthorized copying, modification, distribution, or reverse engineering 
# of this Software, via any medium, is strictly prohibited without 
# prior written permission from IntelPro Technology Co., Ltd..
#
# SPDX-License-Identifier: Proprietary
#======================================================================

"""
Serial monitor for IPRO7 board test automation.
Stdlib only, no pyserial needed: termios on macOS/Linux, the Win32 serial API
(through ctypes) on Windows.

Usage:
  serial_monitor.py <port> [--baud 115200] [--timeout 30]
                           [--send CMD] [--wait-for PATTERN]

Examples:
  # Send reboot and wait for test results
  serial_monitor.py /dev/cu.usbserial-XXXX --send reboot --wait-for "TESTS PASSED|TESTS FAILED"

  # Just monitor serial output
  serial_monitor.py /dev/cu.usbserial-XXXX --timeout 10

  # Windows
  python tools/serial_monitor.py COM5 --send reboot --timeout 10
"""

import sys
import os
import re
import errno
import time
import signal
import argparse

if sys.platform == "win32":
    import ctypes
    from ctypes import wintypes
else:
    import fcntl
    import struct
    import termios
    import select

# Global fd for cleanup in signal handler
_cleanup_fd = None
_cleanup_log = None


if sys.platform == "win32":
    class _DCB(ctypes.Structure):
        _fields_ = [
            ("DCBlength", wintypes.DWORD), ("BaudRate", wintypes.DWORD),
            ("fBinary", wintypes.DWORD, 1), ("fParity", wintypes.DWORD, 1),
            ("fOutxCtsFlow", wintypes.DWORD, 1), ("fOutxDsrFlow", wintypes.DWORD, 1),
            ("fDtrControl", wintypes.DWORD, 2), ("fDsrSensitivity", wintypes.DWORD, 1),
            ("fTXContinueOnXoff", wintypes.DWORD, 1), ("fOutX", wintypes.DWORD, 1),
            ("fInX", wintypes.DWORD, 1), ("fErrorChar", wintypes.DWORD, 1),
            ("fNull", wintypes.DWORD, 1), ("fRtsControl", wintypes.DWORD, 2),
            ("fAbortOnError", wintypes.DWORD, 1), ("fDummy2", wintypes.DWORD, 17),
            ("wReserved", wintypes.WORD), ("XonLim", wintypes.WORD), ("XoffLim", wintypes.WORD),
            ("ByteSize", wintypes.BYTE), ("Parity", wintypes.BYTE), ("StopBits", wintypes.BYTE),
            ("XonChar", ctypes.c_char), ("XoffChar", ctypes.c_char), ("ErrorChar", ctypes.c_char),
            ("EofChar", ctypes.c_char), ("EvtChar", ctypes.c_char), ("wReserved1", wintypes.WORD),
        ]

    class _COMMTIMEOUTS(ctypes.Structure):
        _fields_ = [
            ("ReadIntervalTimeout", wintypes.DWORD),
            ("ReadTotalTimeoutMultiplier", wintypes.DWORD),
            ("ReadTotalTimeoutConstant", wintypes.DWORD),
            ("WriteTotalTimeoutMultiplier", wintypes.DWORD),
            ("WriteTotalTimeoutConstant", wintypes.DWORD),
        ]

    class _COMSTAT(ctypes.Structure):
        _fields_ = [("Flags", wintypes.DWORD), ("cbInQue", wintypes.DWORD),
                    ("cbOutQue", wintypes.DWORD)]

    _k32 = ctypes.WinDLL("kernel32", use_last_error=True)
    _k32.CreateFileW.restype = wintypes.HANDLE
    _k32.CreateFileW.argtypes = [wintypes.LPCWSTR, wintypes.DWORD, wintypes.DWORD, wintypes.LPVOID,
                                 wintypes.DWORD, wintypes.DWORD, wintypes.HANDLE]
    _k32.GetCommState.argtypes = [wintypes.HANDLE, ctypes.POINTER(_DCB)]
    _k32.SetCommState.argtypes = [wintypes.HANDLE, ctypes.POINTER(_DCB)]
    _k32.SetCommTimeouts.argtypes = [wintypes.HANDLE, ctypes.POINTER(_COMMTIMEOUTS)]
    _k32.PurgeComm.argtypes = [wintypes.HANDLE, wintypes.DWORD]
    _k32.ClearCommError.argtypes = [wintypes.HANDLE, ctypes.POINTER(wintypes.DWORD),
                                    ctypes.POINTER(_COMSTAT)]
    _k32.ReadFile.argtypes = [wintypes.HANDLE, wintypes.LPVOID, wintypes.DWORD,
                              ctypes.POINTER(wintypes.DWORD), wintypes.LPVOID]
    _k32.WriteFile.argtypes = [wintypes.HANDLE, wintypes.LPCVOID, wintypes.DWORD,
                               ctypes.POINTER(wintypes.DWORD), wintypes.LPVOID]
    _k32.CloseHandle.argtypes = [wintypes.HANDLE]
    _INVALID_HANDLE = wintypes.HANDLE(-1).value

    class WinSerial:
        """A COM port opened 8N1, DTR/RTS asserted, reads that never block.

        Stands in for the termios file descriptor on Windows. `wait_readable` polls
        the driver's input queue, the counterpart of select() on a tty."""

        def __init__(self, port, baud, write_timeout_ms=5000):
            path = port if port.startswith("\\\\.\\") else "\\\\.\\" + port
            handle = _k32.CreateFileW(path, 0xC0000000, 0, None, 3, 0, None)  # RW, OPEN_EXISTING
            if handle in (None, _INVALID_HANDLE):
                raise ctypes.WinError(ctypes.get_last_error())
            self._h = handle
            try:
                dcb = _DCB()
                dcb.DCBlength = ctypes.sizeof(_DCB)
                self._check(_k32.GetCommState(self._h, ctypes.byref(dcb)))
                dcb.BaudRate = baud
                dcb.ByteSize, dcb.Parity, dcb.StopBits = 8, 0, 0  # 8N1
                dcb.fBinary, dcb.fParity = 1, 0
                dcb.fOutxCtsFlow = dcb.fOutxDsrFlow = dcb.fDsrSensitivity = 0
                dcb.fOutX = dcb.fInX = dcb.fErrorChar = dcb.fNull = dcb.fAbortOnError = 0
                dcb.fDtrControl = dcb.fRtsControl = 1  # ENABLE, as a tty open does
                self._check(_k32.SetCommState(self._h, ctypes.byref(dcb)))
                # MAXDWORD interval + zero totals: ReadFile returns what is queued at once
                timeouts = _COMMTIMEOUTS(0xFFFFFFFF, 0, 0, 0, write_timeout_ms)
                self._check(_k32.SetCommTimeouts(self._h, ctypes.byref(timeouts)))
                self._check(_k32.PurgeComm(self._h, 0x000F))  # abort + clear RX/TX
            except Exception:
                self.close()
                raise

        @staticmethod
        def _check(ok):
            if not ok:
                raise ctypes.WinError(ctypes.get_last_error())

        def in_waiting(self):
            errors = wintypes.DWORD()
            stat = _COMSTAT()
            self._check(_k32.ClearCommError(self._h, ctypes.byref(errors), ctypes.byref(stat)))
            return stat.cbInQue

        def wait_readable(self, timeout):
            deadline = time.time() + timeout
            while True:
                if self.in_waiting():
                    return True
                if time.time() >= deadline:
                    return False
                time.sleep(0.01)

        def read(self, size):
            buf = ctypes.create_string_buffer(size)
            got = wintypes.DWORD()
            self._check(_k32.ReadFile(self._h, buf, size, ctypes.byref(got), None))
            return buf.raw[:got.value]

        def write(self, data):
            done = wintypes.DWORD()
            self._check(_k32.WriteFile(self._h, data, len(data), ctypes.byref(done), None))
            if done.value != len(data):
                raise OSError(f"write timed out ({done.value}/{len(data)} bytes)")

        def close(self):
            if self._h is not None:
                _k32.CloseHandle(self._h)
                self._h = None


def _signal_handler(signum, frame):
    """Clean up and exit on SIGINT/SIGTERM."""
    global _cleanup_fd
    if _cleanup_log:
        try:
            _cleanup_log.close()
        except Exception:
            pass
    if _cleanup_fd is not None:
        fd_to_close = _cleanup_fd
        _cleanup_fd = None
        try:
            close_serial(fd_to_close)
        except Exception:
            pass
    sig_name = "SIGINT" if signum == signal.SIGINT else "SIGTERM"
    print(f"\n[serial_monitor] {sig_name} received, exiting.", file=sys.stderr)
    sys.exit(130 if signum == signal.SIGINT else 143)


def open_serial(port, baud=115200, retries=3, retry_delay=1.0):
    """Open serial port with proper settings using termios.

    Retries on transient failures (port busy, device not ready).
    Returns a file descriptor, or a WinSerial on Windows.
    """
    if sys.platform == "win32":
        return _open_win(port, baud, retries, retry_delay)

    baud_map = {
        9600: termios.B9600,
        19200: termios.B19200,
        38400: termios.B38400,
        57600: termios.B57600,
        115200: termios.B115200,
        230400: termios.B230400,
    }

    # macOS termios stdlib only exposes B-constants up to 230400. For
    # higher rates (e.g. 921600 — the IPRO7 Thread/Matter console default)
    # fall back to the Darwin IOSSIOSPEED ioctl, which accepts an arbitrary
    # integer speed. baud_const stays at the highest standard rate just so
    # tcsetattr() succeeds; the ioctl below overrides the real divisor.
    # Linux termios exposes the high rates too (B921600, B2000000, ...).
    baud_const = baud_map.get(baud) or getattr(termios, f"B{baud}", None)
    use_iossiospeed = baud_const is None
    if use_iossiospeed:
        if sys.platform != "darwin":
            print(f"Unsupported baud rate: {baud}", file=sys.stderr)
            sys.exit(1)
        baud_const = termios.B230400  # placeholder; IOSSIOSPEED sets real rate

    last_err = None
    for attempt in range(1, retries + 1):
        try:
            # Open with O_RDWR | O_NOCTTY | O_NONBLOCK to avoid blocking on DCD
            fd = os.open(port, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
        except OSError as e:
            last_err = e
            if e.errno in (errno.EBUSY, errno.ENOENT, errno.ENXIO) and attempt < retries:
                print(
                    f"[serial_monitor] Port {port} not ready ({e}), "
                    f"retry {attempt}/{retries}...",
                    file=sys.stderr,
                )
                time.sleep(retry_delay)
                continue
            raise

        try:
            # Get current settings
            attrs = termios.tcgetattr(fd)

            # Set baud rate
            attrs[4] = baud_const  # ispeed
            attrs[5] = baud_const  # ospeed

            # Raw mode: no echo, no signals, no processing
            # cflag: 8N1, no flow control, enable receiver, local mode
            attrs[2] = termios.CS8 | termios.CREAD | termios.CLOCAL
            # iflag: no parity check, no flow control, no special handling
            attrs[0] = 0
            # oflag: no output processing
            attrs[1] = 0
            # lflag: no echo, no canonical mode, no signals
            attrs[3] = 0

            # cc: VMIN=0, VTIME=1 (100ms timeout per read)
            attrs[6][termios.VMIN] = 0
            attrs[6][termios.VTIME] = 1

            termios.tcsetattr(fd, termios.TCSANOW, attrs)

            # macOS high-baud override via IOSSIOSPEED ioctl.
            # _IOW('T', 2, speed_t) where speed_t is 8 bytes on 64-bit
            # Darwin → request code 0x80085402; payload is the raw speed.
            if use_iossiospeed:
                IOSSIOSPEED = 0x80085402
                fcntl.ioctl(fd, IOSSIOSPEED, struct.pack("Q", baud))

            # Keep O_NONBLOCK set — we use select() for readiness and
            # non-blocking read to avoid hanging if the port disappears.

            # Flush any stale data
            termios.tcflush(fd, termios.TCIOFLUSH)

            return fd

        except Exception:
            os.close(fd)
            raise

    # Should not reach here, but just in case
    raise last_err


def _open_win(port, baud, retries, retry_delay):
    # ERROR_FILE_NOT_FOUND (2): not enumerated yet; ERROR_ACCESS_DENIED (5): held
    # by another program, the Windows face of EBUSY.
    for attempt in range(1, retries + 1):
        try:
            return WinSerial(port, baud)
        except OSError as e:
            if getattr(e, "winerror", None) in (2, 5) and attempt < retries:
                print(
                    f"[serial_monitor] Port {port} not ready ({e}), "
                    f"retry {attempt}/{retries}...",
                    file=sys.stderr,
                )
                time.sleep(retry_delay)
                continue
            raise


def close_serial(port):
    """Close what open_serial() returned."""
    if sys.platform == "win32":
        port.close()
    else:
        os.close(port)


def _wait_readable(port, timeout):
    if sys.platform == "win32":
        return port.wait_readable(timeout)
    ready, _, _ = select.select([port], [], [], timeout)
    return bool(ready)


def _read_serial(port, size=4096):
    if sys.platform == "win32":
        return port.read(size)
    return os.read(port, size)


def serial_write(fd, data, timeout=5.0):
    """Write data to serial port with timeout protection."""
    raw = data.encode() if isinstance(data, str) else data
    if sys.platform == "win32":
        # WriteFile returns once the driver holds the bytes, bounded by the
        # port's write timeout: nothing to drain.
        try:
            fd.write(raw)
        except OSError as e:
            print(f"[serial_monitor] Write failed: {e}", file=sys.stderr)
            return False
        return True
    try:
        os.write(fd, raw)
    except OSError as e:
        print(f"[serial_monitor] Write failed: {e}", file=sys.stderr)
        return False

    # tcdrain can block forever if the port disappears.
    # Use a thread-based timeout to avoid hanging.
    import threading

    drain_done = threading.Event()

    def _drain():
        try:
            termios.tcdrain(fd)
        except OSError:
            pass
        drain_done.set()

    t = threading.Thread(target=_drain, daemon=True)
    t.start()
    if not drain_done.wait(timeout):
        print(
            f"[serial_monitor] Warning: tcdrain timed out after {timeout}s",
            file=sys.stderr,
        )
    return True


def serial_monitor(fd, timeout=30, wait_for=None, log_file=None):
    """
    Read serial output until timeout or pattern match.
    Returns (output_text, matched_pattern_or_None).
    """
    output_parts = []
    output_len = 0  # Track total length for efficient pattern search
    start = time.time()
    pattern = re.compile(wait_for) if wait_for else None
    consecutive_errors = 0
    max_consecutive_errors = 10

    while True:
        elapsed = time.time() - start
        if timeout > 0 and elapsed >= timeout:
            break

        # Wait for data with 0.5s poll interval (timeout <= 0: until Ctrl-C)
        remaining = timeout - elapsed if timeout > 0 else 0.5
        try:
            ready = _wait_readable(fd, min(0.5, remaining))
        except (ValueError, OSError) as e:
            # fd became invalid (port disconnected)
            print(
                f"\n[serial_monitor] Port disconnected during select: {e}",
                file=sys.stderr,
            )
            break

        if not ready:
            consecutive_errors = 0  # Reset on successful select (just timeout)
            continue

        try:
            chunk = _read_serial(fd)
        except OSError as e:
            if e.errno == errno.EAGAIN:
                # Non-blocking read, no data available yet
                continue
            consecutive_errors += 1
            if consecutive_errors >= max_consecutive_errors:
                print(
                    f"\n[serial_monitor] Too many read errors ({e}), exiting.",
                    file=sys.stderr,
                )
                break
            continue

        if not chunk:
            # Empty read = EOF / port disconnected
            consecutive_errors += 1
            if consecutive_errors >= max_consecutive_errors:
                print(
                    "\n[serial_monitor] Port returned EOF repeatedly, "
                    "device may have disconnected.",
                    file=sys.stderr,
                )
                break
            time.sleep(0.1)
            continue

        # Successfully read data
        consecutive_errors = 0
        text = chunk.decode("utf-8", errors="replace")
        output_parts.append(text)
        prev_len = output_len
        output_len += len(text)

        # Print to stdout in real-time
        sys.stdout.write(text)
        sys.stdout.flush()

        # Write to log file if specified
        if log_file:
            log_file.write(text)
            log_file.flush()

        # Check for pattern match — only search the new data plus overlap
        if pattern:
            # Search with overlap to catch patterns split across chunks
            overlap = min(256, prev_len)
            if overlap > 0:
                # Reconstruct just the tail portion for searching
                search_start = prev_len - overlap
                # Build search text from relevant parts
                search_text = "".join(output_parts)
                search_region = search_text[search_start:]
            else:
                search_region = text

            m = pattern.search(search_region)
            if m:
                # Give a moment for trailing output
                time.sleep(0.5)
                _drain_remaining(fd, output_parts, log_file)
                return "".join(output_parts), m.group(0)

    return "".join(output_parts), None


def _drain_remaining(fd, output_parts, log_file, drain_time=0.3):
    """Read any remaining data after a pattern match."""
    deadline = time.time() + drain_time
    while time.time() < deadline:
        try:
            ready = _wait_readable(fd, 0.1)
        except (ValueError, OSError):
            break
        if not ready:
            break
        try:
            tail = _read_serial(fd)
            if not tail:
                break
            text = tail.decode("utf-8", errors="replace")
            output_parts.append(text)
            sys.stdout.write(text)
            sys.stdout.flush()
            if log_file:
                log_file.write(text)
                log_file.flush()
        except OSError:
            break


def main():
    global _cleanup_fd, _cleanup_log

    parser = argparse.ArgumentParser(description="Serial monitor for IPRO7 board")
    parser.add_argument("port", help="Serial port (e.g., /dev/cu.usbserial-XXXX, COM5)")
    parser.add_argument("--baud", type=int, default=115200, help="Baud rate")
    parser.add_argument("--timeout", type=int, default=30,
                        help="Timeout in seconds (0: run until Ctrl-C)")
    parser.add_argument("--send", help="Command to send before monitoring")
    parser.add_argument("--wait-for", help="Regex pattern to wait for")
    parser.add_argument("--log", help="Save raw serial output to file")
    args = parser.parse_args()

    # On Windows a redirected stdout uses the ANSI code page (cp950 on Traditional
    # Chinese systems), which cannot hold every character a board prints, and text
    # mode would turn the board's \r\n into \r\r\n.
    if sys.platform == "win32":
        sys.stdout.reconfigure(errors="replace", newline="")

    # Install signal handlers for clean shutdown
    signal.signal(signal.SIGINT, _signal_handler)
    signal.signal(signal.SIGTERM, _signal_handler)

    try:
        fd = open_serial(args.port, args.baud)
    except OSError as e:
        print(f"Failed to open {args.port}: {e}", file=sys.stderr)
        sys.exit(3)

    _cleanup_fd = fd

    log_fh = None
    if args.log:
        os.makedirs(os.path.dirname(args.log) or ".", exist_ok=True)
        log_fh = open(args.log, "w", encoding="utf-8", newline="")
        _cleanup_log = log_fh

    try:
        # Send command if specified
        if args.send:
            if not serial_write(fd, f"{args.send}\r\n"):
                print(
                    f"[serial_monitor] Failed to send command: {args.send}",
                    file=sys.stderr,
                )
                sys.exit(3)
            print(f"[serial_monitor] Sent: {args.send}", file=sys.stderr)

        # Monitor output
        output, match = serial_monitor(fd, args.timeout, args.wait_for, log_file=log_fh)

        if match:
            if "PASSED" in match:
                print(f"\n[serial_monitor] MATCHED: {match}", file=sys.stderr)
                sys.exit(0)
            else:
                print(f"\n[serial_monitor] MATCHED: {match}", file=sys.stderr)
                sys.exit(1)
        else:
            print(f"\n[serial_monitor] TIMEOUT after {args.timeout}s", file=sys.stderr)
            sys.exit(2)
    finally:
        fd_to_close = _cleanup_fd
        _cleanup_fd = None
        _cleanup_log = None
        if log_fh:
            log_fh.close()
        if fd_to_close is not None:
            close_serial(fd_to_close)


if __name__ == "__main__":
    main()
