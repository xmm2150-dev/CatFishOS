#!/usr/bin/env python3
"""usb_log_reader.py - host side of the CatFishOS USB log transport.

Finds the CatFishOS vendor device (058b:0041, bulk IN EP 0x81) and prints
everything it sends.  Requires pyusb:  pip install pyusb

Usage:
    python3 host/usb_log_reader.py

Workflow: start this reader first (it retries until the device appears
and survives disconnect/re-enumeration), then in another terminal boot
the OS:
    openifwd ram-boot -p usb -i dwdtoolsrc/CatFishOS/build/CatFishOS.bin \
        --addr 0x60000000 --entry 0x60000000
After RAM_EXEC the agent soft-disconnects USB and CatFishOS re-enumerates
as the log device; this reader picks it up and streams [BOOT]/[USB]/
[ICU]/[TICK] lines.  On Windows the device needs a WinUSB driver
(e.g. via Zadig) before pyusb can claim it - Linux needs none (vendor
class, no kernel driver binds).

Note: never call set_configuration() in the retry loop - if a previous
iteration claimed the interface and was not disposed, set_configuration
fails EBUSY against *ourselves*.  Resources are disposed in finally.
"""

import sys
import time

try:
    import usb.core
    import usb.util
except ImportError:
    print("[-] pyusb not installed: pip install pyusb", file=sys.stderr)
    sys.exit(1)

VID, PID = 0x058B, 0x0041
EP_IN = 0x81


def is_catfish_log_device(dev) -> bool:
    """Match CatFishOS log transport only (never hijack open_psi EP 0x02/0x83)."""
    try:
        cfg = dev.get_active_configuration()
    except usb.core.USBError:
        try:
            cfg = dev[0]
        except Exception:
            return False
    if cfg.bNumInterfaces != 1:
        return False
    intf = cfg[(0, 0)]
    if intf.bInterfaceClass != 0xFF or intf.bNumEndpoints != 1:
        return False
    ep = intf[0]
    if ep.bEndpointAddress != EP_IN or usb.util.endpoint_type(ep.bmAttributes) != usb.util.ENDPOINT_TYPE_BULK:
        return False
    if dev.iProduct:
        try:
            prod = usb.util.get_string(dev, dev.iProduct)
            if prod and "LOG" not in prod:
                return False
        except usb.core.USBError:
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


def stream(dev):
    try:
        dev.detach_kernel_driver(0)
    except (usb.core.USBError, NotImplementedError):
        pass  # no kernel driver bound (the expected case for vendor class)
    try:
        dev.get_active_configuration()
    except usb.core.USBError:
        dev.set_configuration(1)  # kernel has not configured it yet
    usb.util.claim_interface(dev, 0)
    print("[*] connected, streaming log (Ctrl+C to stop)", file=sys.stderr)
    while True:
        try:
            data = dev.read(EP_IN, 512, timeout=1000)
        except usb.core.USBTimeoutError:
            continue
        if data:
            sys.stdout.write(data.tobytes().decode("utf-8", errors="replace"))
            sys.stdout.flush()


def main() -> int:
    print("[*] waiting for CatFishOS USB log device 058b:0041 ...", file=sys.stderr)
    while True:
        dev = find_device()
        try:
            stream(dev)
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
    sys.exit(main())
