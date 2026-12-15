#!/usr/bin/env python3
"""usb_log_reader.py - host side of the CatFishOS USB log + shell transport.

Finds the CatFishOS vendor device (058b:0041, bulk IN EP 0x81, optional
bulk OUT EP 0x02) and prints everything it sends.  Requires pyusb:
    pip install pyusb

Usage:
    python3 host/usb_log_reader.py       # log reader only
    python3 host/usb_log_reader.py -i    # log reader + interactive shell (EP 0x02)

Workflow: start this reader first (it retries until the device appears
and survives disconnect/re-enumeration), then in another terminal boot
the OS:
    openifwd ram-boot -p usb -i dwdtoolsrc/CatFishOS/build/CatFishOS.bin \
        --addr 0x60000000 --entry 0x60000000
After RAM_EXEC the agent soft-disconnects USB and CatFishOS re-enumerates
as the log device; this reader picks it up and streams [BOOT]/[USB]/
[ICU]/[TICK]/[SHELL] lines.  On Windows the device needs a WinUSB driver
(e.g. via Zadig) before pyusb can claim it - Linux needs none (vendor
class, no kernel driver binds).

Note: never call set_configuration() in the retry loop - if a previous
iteration claimed the interface and was not disposed, set_configuration
fails EBUSY against *ourselves*.  Resources are disposed in finally.
"""

import argparse
import queue
import sys
import threading
import time

try:
    import usb.core
    import usb.util
except ImportError:
    print("[-] pyusb not installed: pip install pyusb", file=sys.stderr)
    sys.exit(1)

VID, PID = 0x058B, 0x0041
EP_IN = 0x81
EP_OUT = 0x02


def _match_endpoints(intf) -> tuple[bool, bool]:
    """Return (matches_catfish, has_bulk_out) for interface descriptor."""
    if intf.bInterfaceClass != 0xFF or intf.bNumEndpoints not in (1, 2):
        return False, False
    addrs = set()
    for ep in intf:
        if usb.util.endpoint_type(ep.bmAttributes) != usb.util.ENDPOINT_TYPE_BULK:
            return False, False
        addrs.add(ep.bEndpointAddress)
    if EP_IN not in addrs:
        return False, False
    if intf.bNumEndpoints == 2 and EP_OUT not in addrs:
        return False, False
    return True, (EP_OUT in addrs)


def is_catfish_log_device(dev) -> bool:
    """Match CatFishOS log/shell device (never hijack open_psi EP 0x02/0x83)."""
    try:
        cfg = dev.get_active_configuration()
    except usb.core.USBError:
        try:
            cfg = dev[0]
        except Exception:
            return False
    if cfg.bNumInterfaces != 1:
        return False
    ok, _ = _match_endpoints(cfg[(0, 0)])
    if not ok:
        return False
    if dev.iProduct:
        try:
            prod = usb.util.get_string(dev, dev.iProduct)
            if prod and "LOG" not in prod:
                return False
        except (usb.core.USBError, ValueError):
            pass  # endpoint layout already distinguishes CatFishOS from open_psi
    return True


def find_device():
    while True:
        devs = usb.core.find(find_all=True, idVendor=VID, idProduct=PID)
        for dev in devs:
            if is_catfish_log_device(dev):
                return dev
            try:
                usb.util.dispose_resources(dev)
            except Exception:
                pass
        time.sleep(0.5)


def _start_stdin_thread(tx_q: queue.Queue) -> None:
    def _worker():
        while True:
            line = sys.stdin.readline()
            if not line:
                return
            tx_q.put(line.encode("utf-8", errors="replace"))

    t = threading.Thread(target=_worker, daemon=True)
    t.start()


def stream(dev, tx_q: queue.Queue | None):
    try:
        dev.detach_kernel_driver(0)
    except (usb.core.USBError, NotImplementedError):
        pass  # no kernel driver bound (the expected case for vendor class)
    try:
        cfg = dev.get_active_configuration()
    except usb.core.USBError:
        dev.set_configuration(1)  # kernel has not configured it yet
        cfg = dev.get_active_configuration()
    _, has_out = _match_endpoints(cfg[(0, 0)])
    usb.util.claim_interface(dev, 0)
    mode = "log+shell (EP 0x81/0x02)" if (tx_q is not None and has_out) else "log (EP 0x81)"
    print(f"[*] connected [{mode}], streaming log (Ctrl+C to stop)", file=sys.stderr)
    if tx_q is not None and not has_out:
        print("[!] device has no EP 0x02 OUT endpoint; shell input disabled", file=sys.stderr)

    read_timeout = 50 if (tx_q is not None and has_out) else 1000
    while True:
        if tx_q is not None and has_out:
            while not tx_q.empty():
                payload = tx_q.get_nowait()
                for off in range(0, len(payload), 64):
                    dev.write(EP_OUT, payload[off:off + 64], timeout=1000)
        try:
            data = dev.read(EP_IN, 512, timeout=read_timeout)
        except usb.core.USBTimeoutError:
            continue
        if data:
            sys.stdout.write(data.tobytes().decode("utf-8", errors="replace"))
            sys.stdout.flush()


def main() -> int:
    ap = argparse.ArgumentParser(description="CatFishOS USB log reader and interactive shell")
    ap.add_argument("-i", "--shell", action="store_true",
                    help="forward stdin lines to CatFishOS shell over Bulk OUT EP 0x02")
    args = ap.parse_args()

    tx_q: queue.Queue | None = None
    if args.shell:
        tx_q = queue.Queue()
        _start_stdin_thread(tx_q)

    print("[*] waiting for CatFishOS USB log device 058b:0041 ...", file=sys.stderr)
    while True:
        dev = find_device()
        try:
            stream(dev, tx_q)
        except usb.core.USBError as e:
            if getattr(e, "errno", None) == 16:  # EBUSY
                print("[!] device present but interface busy (EBUSY): a kernel "
                      "driver bound it or another tool holds 058b:0041. "
                      "Check: lsusb -v -d 058b:0041 | grep Driver; try running "
                      "this reader with sudo. Retrying...", file=sys.stderr)
            else:
                print(f"[*] device gone ({e}), waiting for re-enumeration ...",
                      file=sys.stderr)
        finally:
            try:
                usb.util.dispose_resources(dev)
            except Exception:
                pass
        time.sleep(0.5)


if __name__ == "__main__":
    try:
        sys.exit(main())
    except KeyboardInterrupt:
        sys.exit(0)
