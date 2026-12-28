#!/usr/bin/env python3
"""usb_log_reader.py - host side of the CatFishOS USB log + shell transport.

Finds the CatFishOS vendor device (058b:0041, bulk IN EP 0x81, optional
bulk OUT EP 0x02) and streams logs while keeping interactive input cleanly
separated from incoming debug output.  Requires pyusb:
    pip install pyusb

Usage:
    python3 host/usb_log_reader.py          # log reader only
    python3 host/usb_log_reader.py -i       # split-screen interactive shell
    python3 host/usb_log_reader.py -i --plain   # plain line-buffered shell
    python3 host/usb_log_reader.py --exec "audio beep 1000 5000; audio xpeek 5de0 18"
    python3 host/usb_log_reader.py --script cmds.txt --wait 1.5

Interactive console features (when -i is used on a TTY):
  * Fixed bottom prompt + status bar; incoming logs scroll in their own region
    and never overwrite what you are typing.
  * Multi-line paste (bracketed and unbracketed) automatically queues commands
    and sends them sequentially with --delay-ms pacing (default 40 ms).
  * Line editing: Left/Right, Home/End, Ctrl+A/E/K/U/W, Backspace/Delete,
    Up/Down history, Ctrl+L clear log pane, Ctrl+C exit.
  * Local meta-commands: :sleep <ms>, :clear, :help, :quit.
  * Empty lines and "# ..." comment lines are skipped inside pasted batches,
    --exec, and --script.

Workflow: start this reader first (it retries until the device appears
and survives disconnect/re-enumeration), then in another terminal boot
the OS:
    openifwd ram-boot -p usb -i dwdtoolsrc/CatFishOS/build/CatFishOS.bin \\
        --addr 0x60000000 --entry 0x60000000

Note: never call set_configuration() in the retry loop - if a previous
iteration claimed the interface and was not disposed, set_configuration
fails EBUSY against *ourselves*.  Resources are disposed in finally.
"""

import argparse
import codecs
import os
import queue
import re
import select
import shutil
import signal
import sys
import threading
import time

try:
    import termios
    import tty
    _HAS_TERMIOS = True
except ImportError:
    _HAS_TERMIOS = False

try:
    import usb.core
    import usb.util
except ImportError:
    print("[-] pyusb not installed: pip install pyusb", file=sys.stderr)
    sys.exit(1)

VID, PID = 0x058B, 0x0041
EP_IN = 0x81
EP_OUT = 0x02

PROMPT = "catfish> "
MAX_HISTORY = 200
_ANSI_RE = re.compile(r"\x1b\[[0-9;?]*[ -/]*[@-~]")
_PASTE_START = "\x1b[200~"
_PASTE_END = "\x1b[201~"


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


def find_device(stop_event: threading.Event | None = None):
    while True:
        if stop_event is not None and stop_event.is_set():
            return None
        devs = usb.core.find(find_all=True, idVendor=VID, idProduct=PID)
        for dev in devs:
            if is_catfish_log_device(dev):
                return dev
            try:
                usb.util.dispose_resources(dev)
            except Exception:
                pass
        if stop_event is not None:
            if stop_event.wait(0.5):
                return None
        else:
            time.sleep(0.5)


def parse_batch_lines(text: str, split_semicolon: bool = False) -> list[str]:
    """Split batch/pasted text into clean command lines (skips blanks/#)."""
    text = text.replace("\r\n", "\n").replace("\r", "\n")
    raw_lines = text.split("\n")
    out: list[str] = []
    for raw in raw_lines:
        parts = raw.split(";") if split_semicolon else [raw]
        for p in parts:
            cmd = p.strip()
            if not cmd or cmd.startswith("#"):
                continue
            out.append(cmd)
    return out


def _visible_len(s: str) -> int:
    return len(_ANSI_RE.sub("", s))


def _fit_line(s: str, width: int) -> str:
    """Pad or truncate plain text to fit within width columns."""
    if width <= 0:
        return ""
    if len(s) >= width:
        return s[:width]
    return s + " " * (width - len(s))


class ConsoleUI:
    """Output & optional split-screen ANSI console for CatFishOS USB logs."""

    def __init__(self, split_screen: bool, log_file: str | None = None):
        self.split = split_screen
        self._lock = threading.Lock()
        self._log_fp = open(log_file, "a", encoding="utf-8", buffering=1) if log_file else None
        self._fd_out = sys.stdout.fileno()
        self._status = "waiting for 058b:0041..."
        self._queued = 0
        self._buf = ""
        self._cursor = 0
        self._rows = 24
        self._cols = 80
        self._log_bottom = 22
        self._log_row = 1
        self._log_col = 1
        self._need_resize = False
        self._active = False
        self._color = self.split or sys.stdout.isatty()
        self._prev_sigwinch = None

    def start(self) -> None:
        if not self.split:
            return
        with self._lock:
            self._update_size()
            self._active = True
            self._log_row = 1
            self._log_col = 1
            out = (
                "\x1b[?2004h"          # enable bracketed paste
                "\x1b[2J"              # clear screen
                f"\x1b[1;{self._log_bottom}r"  # scroll region for logs
                + self._render_status_seq()
                + self._render_prompt_seq()
            )
            self._write_raw(out)
        if hasattr(signal, "SIGWINCH"):
            self._prev_sigwinch = signal.signal(signal.SIGWINCH, self._on_sigwinch)

    def stop(self) -> None:
        if self._prev_sigwinch is not None and hasattr(signal, "SIGWINCH"):
            signal.signal(signal.SIGWINCH, self._prev_sigwinch)
            self._prev_sigwinch = None
        if self.split and self._active:
            with self._lock:
                self._active = False
                out = (
                    "\x1b[?2004l"          # disable bracketed paste
                    "\x1b[r"               # reset scroll region
                    f"\x1b[{self._rows};1H\x1b[K\n"
                )
                self._write_raw(out)
        if self._log_fp is not None:
            try:
                self._log_fp.close()
            except OSError:
                pass
            self._log_fp = None

    def _on_sigwinch(self, _signum, _frame) -> None:
        self._need_resize = True

    def _update_size(self) -> None:
        sz = shutil.get_terminal_size((80, 24))
        self._cols = max(20, sz.columns)
        self._rows = max(4, sz.lines)
        self._log_bottom = self._rows - 2
        if self._log_row > self._log_bottom:
            self._log_row = self._log_bottom

    def _write_raw(self, text: str) -> None:
        if not text:
            return
        data = text.encode("utf-8", errors="replace")
        view = memoryview(data)
        sent = 0
        while sent < len(view):
            try:
                n = os.write(self._fd_out, view[sent:])
            except BlockingIOError:
                time.sleep(0.002)
                continue
            except OSError:
                return
            if n <= 0:
                return
            sent += n

    def _handle_resize_locked(self) -> str:
        if not self._need_resize or not self._active:
            return ""
        self._need_resize = False
        self._update_size()
        return (
            f"\x1b[1;{self._log_bottom}r"
            f"\x1b[{self._rows - 1};1H\x1b[K"
            + self._render_status_seq()
            + self._render_prompt_seq()
        )

    def _render_status_seq(self) -> str:
        q_part = f" | q={self._queued}" if self._queued > 0 else ""
        left = f" CatFishOS [{self._status}{q_part}] "
        right = " paste OK | Up/Dn hist | Ctrl+L clr | :help | Ctrl+C exit "
        avail = self._cols - len(left)
        if avail >= len(right) + 2:
            bar = left + ("-" * (avail - len(right))) + right
        elif avail > 0:
            bar = left + ("-" * avail)
        else:
            bar = left
        bar = _fit_line(bar, self._cols)
        return f"\x1b[{self._rows - 1};1H\x1b[7m{bar}\x1b[0m"

    def _render_prompt_seq(self) -> str:
        plen = len(PROMPT)
        avail = max(1, self._cols - plen)
        # Scroll input horizontally if typed command exceeds terminal width.
        if self._cursor < avail:
            start = 0
        else:
            start = self._cursor - avail + 1
        visible = self._buf[start:start + avail]
        cur_col = plen + (self._cursor - start) + 1
        cur_col = min(self._cols, max(1, cur_col))
        return f"\x1b[{self._rows};1H\x1b[1;32m{PROMPT}\x1b[0m{visible}\x1b[K\x1b[{self._rows};{cur_col}H"

    def _emit_log_locked(self, text: str, ansi_prefix: str = "", ansi_suffix: str = "") -> str:
        """Emit text strictly inside the scroll region 1.._log_bottom."""
        if not text:
            return ""
        text = text.replace("\r\n", "\n").replace("\r", "")
        seq: list[str] = [f"\x1b[{self._log_row};{self._log_col}H"]
        if ansi_prefix:
            seq.append(ansi_prefix)
        i = 0
        n = len(text)
        cols = self._cols
        while i < n:
            ch = text[i]
            if ch == "\n":
                if ansi_suffix:
                    seq.append(ansi_suffix)
                seq.append("\r\n")
                if ansi_prefix:
                    seq.append(ansi_prefix)
                if self._log_row < self._log_bottom:
                    self._log_row += 1
                self._log_col = 1
                i += 1
                continue
            # Wrap explicitly at cols-1 so auto-margin/pending-wrap never double-advances.
            if self._log_col >= cols:
                seq.append(ch)
                if ansi_suffix:
                    seq.append(ansi_suffix)
                seq.append("\r\n")
                if ansi_prefix:
                    seq.append(ansi_prefix)
                if self._log_row < self._log_bottom:
                    self._log_row += 1
                self._log_col = 1
                i += 1
                continue
            # Batch contiguous printable chars up to remaining width on row.
            rem = cols - self._log_col
            j = i
            while j < n and text[j] != "\n" and (j - i) < rem:
                j += 1
            seq.append(text[i:j])
            self._log_col += (j - i)
            i = j
        if ansi_suffix:
            seq.append(ansi_suffix)
        return "".join(seq)

    def _log_file_write(self, text: str) -> None:
        if self._log_fp is None or not text:
            return
        try:
            self._log_fp.write(text.replace("\r\n", "\n"))
        except OSError:
            pass

    def write_device_log(self, text: str) -> None:
        if not text:
            return
        self._log_file_write(text)
        if not self.split:
            sys.stdout.write(text)
            sys.stdout.flush()
            return
        with self._lock:
            out = self._handle_resize_locked()
            if self._active:
                out += self._emit_log_locked(text)
                out += self._render_prompt_seq()
                self._write_raw(out)

    def write_info(self, text: str, kind: str = "info") -> None:
        line = text if text.endswith("\n") else (text + "\n")
        if kind == "tx":
            self._log_file_write(line)
        if not self.split:
            stream = sys.stdout if kind == "tx" else sys.stderr
            if self._color and kind == "tx":
                stream.write(f"\x1b[36m{line}\x1b[0m")
            else:
                stream.write(line)
            stream.flush()
            return
        prefix, suffix = "", ""
        if kind == "tx":
            prefix, suffix = "\x1b[36m", "\x1b[0m"
        elif kind == "warn":
            prefix, suffix = "\x1b[33m", "\x1b[0m"
        elif kind == "meta":
            prefix, suffix = "\x1b[2m", "\x1b[0m"
        with self._lock:
            out = self._handle_resize_locked()
            if self._active:
                if self._log_col > 1:
                    out += self._emit_log_locked("\n")
                out += self._emit_log_locked(line, prefix, suffix)
                out += self._render_prompt_seq()
                self._write_raw(out)

    def set_status(self, status: str | None = None, queued: int | None = None) -> None:
        changed = False
        with self._lock:
            if status is not None and status != self._status:
                self._status = status
                changed = True
            if queued is not None and queued != self._queued:
                self._queued = queued
                changed = True
            if self.split and self._active and (changed or self._need_resize):
                out = self._handle_resize_locked()
                out += self._render_status_seq()
                out += self._render_prompt_seq()
                self._write_raw(out)

    def set_input_state(self, buf: str, cursor: int) -> None:
        if not self.split:
            return
        with self._lock:
            self._buf = buf
            self._cursor = max(0, min(len(buf), cursor))
            if self._active:
                out = self._handle_resize_locked()
                out += self._render_prompt_seq()
                self._write_raw(out)

    def clear_log(self) -> None:
        if not self.split:
            return
        with self._lock:
            self._handle_resize_locked()
            if self._active:
                # Clear only rows 1.._log_bottom.
                seq = [f"\x1b[{r};1H\x1b[K" for r in range(1, self._log_bottom + 1)]
                self._log_row = 1
                self._log_col = 1
                seq.append(self._render_status_seq())
                seq.append(self._render_prompt_seq())
                self._write_raw("".join(seq))

    def poll_resize(self) -> None:
        if not self.split or not self._need_resize:
            return
        with self._lock:
            out = self._handle_resize_locked()
            if out:
                self._write_raw(out)


class SplitInputReader:
    """Raw/cbreak stdin reader with bracketed paste, line editing, and history."""

    def __init__(
        self,
        ui: ConsoleUI,
        tx_q: queue.Queue,
        stop_event: threading.Event,
        on_local_cmd,
    ):
        self.ui = ui
        self.tx_q = tx_q
        self.stop_event = stop_event
        self.on_local_cmd = on_local_cmd
        self._buf = ""
        self._cursor = 0
        self._history: list[str] = []
        self._hist_idx: int | None = None
        self._hist_draft = ""
        self._in_paste = False
        self._paste_buf = ""
        self._pending = ""
        self._decoder = codecs.getincrementaldecoder("utf-8")("replace")

    def _sync(self) -> None:
        self.ui.set_input_state(self._buf, self._cursor)

    def _remember(self, line: str) -> None:
        if not line:
            return
        if not self._history or self._history[-1] != line:
            self._history.append(line)
            if len(self._history) > MAX_HISTORY:
                del self._history[0]

    def _submit_one(self, line: str, from_batch: bool = False) -> None:
        cmd = line.strip() if from_batch else line.strip("\r\n")
        if not cmd:
            return
        if from_batch and cmd.startswith("#"):
            return
        if cmd in (":quit", ":exit"):
            self.stop_event.set()
            return
        if cmd == ":clear":
            self.ui.clear_log()
            return
        if cmd == ":help":
            self.on_local_cmd(cmd)
            return
        self._remember(cmd)
        self.tx_q.put(cmd)
        self.ui.set_status(queued=self.tx_q.qsize())

    def _flush_paste(self) -> None:
        text = self._paste_buf
        self._paste_buf = ""
        self._in_paste = False
        if not text:
            return
        norm = text.replace("\r\n", "\n").replace("\r", "\n")
        if "\n" not in norm:
            self._insert_text(norm)
            return
        lines = parse_batch_lines(norm, split_semicolon=False)
        if not lines:
            return
        self.ui.write_info(f"[paste] queued {len(lines)} command(s)", kind="meta")
        for ln in lines:
            self._submit_one(ln, from_batch=True)

    def _insert_text(self, s: str) -> None:
        if not s:
            return
        clean = "".join(ch for ch in s if ch >= " " or ch == "\t").replace("\t", " ")
        if not clean:
            return
        self._buf = self._buf[:self._cursor] + clean + self._buf[self._cursor:]
        self._cursor += len(clean)
        self._hist_idx = None

    def _history_up(self) -> None:
        if not self._history:
            return
        if self._hist_idx is None:
            self._hist_draft = self._buf
            self._hist_idx = len(self._history) - 1
        elif self._hist_idx > 0:
            self._hist_idx -= 1
        self._buf = self._history[self._hist_idx]
        self._cursor = len(self._buf)

    def _history_down(self) -> None:
        if self._hist_idx is None:
            return
        if self._hist_idx + 1 < len(self._history):
            self._hist_idx += 1
            self._buf = self._history[self._hist_idx]
        else:
            self._hist_idx = None
            self._buf = self._hist_draft
        self._cursor = len(self._buf)

    def _process_csi(self, final: str, params: str) -> None:
        if final == "A":
            self._history_up()
        elif final == "B":
            self._history_down()
        elif final == "C":
            if self._cursor < len(self._buf):
                self._cursor += 1
        elif final == "D":
            if self._cursor > 0:
                self._cursor -= 1
        elif final in ("H",) or (final == "~" and params in ("1", "7")):
            self._cursor = 0
        elif final in ("F",) or (final == "~" and params in ("4", "8")):
            self._cursor = len(self._buf)
        elif final == "~" and params == "3":
            if self._cursor < len(self._buf):
                self._buf = self._buf[:self._cursor] + self._buf[self._cursor + 1:]

    def _feed_text(self, chunk: str, final_flush: bool = False) -> None:
        data = self._pending + chunk
        self._pending = ""
        # Detect unbracketed multi-line paste (2+ line breaks in one read).
        batch_in_chunk = (data.replace("\r\n", "\n").replace("\r", "\n").count("\n") >= 2)
        i = 0
        n = len(data)
        dirty = False
        while i < n:
            if self._in_paste:
                end_idx = data.find(_PASTE_END, i)
                if end_idx != -1:
                    self._paste_buf += data[i:end_idx]
                    self._flush_paste()
                    i = end_idx + len(_PASTE_END)
                    dirty = True
                    continue
                # Hold back possible partial end marker across reads.
                keep = 0
                max_k = min(len(_PASTE_END) - 1, n - i)
                if not final_flush:
                    for k in range(max_k, 0, -1):
                        if data.endswith(_PASTE_END[:k]):
                            keep = k
                            break
                self._paste_buf += data[i:n - keep]
                self._pending = data[n - keep:] if keep else ""
                break

            ch = data[i]
            if ch == "\x1b":
                if data.startswith(_PASTE_START, i):
                    self._in_paste = True
                    self._paste_buf = ""
                    i += len(_PASTE_START)
                    continue
                if i + 1 >= n:
                    if not final_flush:
                        self._pending = data[i:]
                    break
                nxt = data[i + 1]
                if nxt == "[":
                    j = i + 2
                    while j < n and not ("@" <= data[j] <= "~"):
                        j += 1
                    if j >= n:
                        if not final_flush:
                            self._pending = data[i:]
                        break
                    params = data[i + 2:j]
                    final = data[j]
                    self._process_csi(final, params)
                    dirty = True
                    i = j + 1
                    continue
                if nxt == "O":
                    if i + 2 >= n:
                        if not final_flush:
                            self._pending = data[i:]
                        break
                    self._process_csi(data[i + 2], "")
                    dirty = True
                    i += 3
                    continue
                i += 1
                continue

            if ch in ("\r", "\n"):
                if ch == "\r" and i + 1 < n and data[i + 1] == "\n":
                    i += 1
                line = self._buf
                self._buf = ""
                self._cursor = 0
                self._hist_idx = None
                self._hist_draft = ""
                self._submit_one(line, from_batch=batch_in_chunk)
                dirty = True
                i += 1
                continue

            if ch in ("\x7f", "\x08"):
                if self._cursor > 0:
                    self._buf = self._buf[:self._cursor - 1] + self._buf[self._cursor:]
                    self._cursor -= 1
                    dirty = True
                i += 1
                continue
            if ch == "\x01":  # Ctrl+A
                self._cursor = 0
                dirty = True
            elif ch == "\x05":  # Ctrl+E
                self._cursor = len(self._buf)
                dirty = True
            elif ch == "\x0b":  # Ctrl+K
                self._buf = self._buf[:self._cursor]
                dirty = True
            elif ch == "\x15":  # Ctrl+U
                self._buf = self._buf[self._cursor:]
                self._cursor = 0
                dirty = True
            elif ch == "\x17":  # Ctrl+W
                j = self._cursor
                while j > 0 and self._buf[j - 1] == " ":
                    j -= 1
                while j > 0 and self._buf[j - 1] != " ":
                    j -= 1
                self._buf = self._buf[:j] + self._buf[self._cursor:]
                self._cursor = j
                dirty = True
            elif ch == "\x0c":  # Ctrl+L
                self.ui.clear_log()
                dirty = True
            elif ch == "\x03":  # Ctrl+C
                self.stop_event.set()
                return
            elif ch == "\x04":  # Ctrl+D
                if not self._buf:
                    self.stop_event.set()
                    return
                if self._cursor < len(self._buf):
                    self._buf = self._buf[:self._cursor] + self._buf[self._cursor + 1:]
                    dirty = True
            elif ch >= " " or ch == "\t":
                self._insert_text(ch)
                dirty = True
            i += 1

        if dirty:
            self._sync()

    def run(self) -> None:
        fd = sys.stdin.fileno()
        old_attr = termios.tcgetattr(fd)
        try:
            new_attr = termios.tcgetattr(fd)
            # Cbreak/raw-like: read immediately, suppress echo & ISIG so prompt stays intact.
            new_attr[0] &= ~(termios.BRKINT | termios.ICRNL | termios.INPCK | termios.ISTRIP | termios.IXON)
            new_attr[3] &= ~(termios.ECHO | termios.ICANON | termios.IEXTEN | termios.ISIG)
            new_attr[6][termios.VMIN] = 1
            new_attr[6][termios.VTIME] = 0
            termios.tcsetattr(fd, termios.TCSADRAIN, new_attr)

            while not self.stop_event.is_set():
                self.ui.poll_resize()
                timeout = 0.05 if not self._in_paste else 0.2
                rlist, _, _ = select.select([fd], [], [], timeout)
                if not rlist:
                    if self._in_paste:
                        self._flush_paste()
                        self._sync()
                    continue
                raw = os.read(fd, 4096)
                if not raw:
                    self.stop_event.set()
                    return
                text = self._decoder.decode(raw, final=False)
                self._feed_text(text)
        finally:
            termios.tcsetattr(fd, termios.TCSADRAIN, old_attr)


def _start_plain_stdin_thread(
    tx_q: queue.Queue,
    ui: ConsoleUI,
    stop_event: threading.Event,
) -> threading.Thread:
    def _worker():
        while not stop_event.is_set():
            line = sys.stdin.readline()
            if not line:
                return
            cmd = line.strip()
            if not cmd or cmd.startswith("#"):
                continue
            if cmd in (":quit", ":exit"):
                stop_event.set()
                return
            tx_q.put(cmd)
            ui.set_status(queued=tx_q.qsize())

    t = threading.Thread(target=_worker, daemon=True)
    t.start()
    return t


def _print_local_help(ui: ConsoleUI) -> None:
    ui.write_info(
        "[console] Local commands:\n"
        "  :sleep <ms>  - pause batch queue for <ms> ms (logs keep streaming)\n"
        "  :clear       - clear log region (also Ctrl+L)\n"
        "  :help        - show this help\n"
        "  :quit        - exit reader (also Ctrl+C / Ctrl+D on empty line)\n"
        "  Paste multi-line text directly to queue commands sequentially.\n",
        kind="meta",
    )


def stream(
    dev,
    ui: ConsoleUI,
    tx_q: queue.Queue | None,
    stop_event: threading.Event,
    delay_ms: int,
    exit_after_batch: float | None,
    until_re: re.Pattern | None = None,
    deadline: float | None = None,
) -> bool:
    """Stream USB logs and drain tx_q. Returns True if batch completed & should exit."""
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

    mode = "EP 0x81/0x02" if (tx_q is not None and has_out) else "EP 0x81"
    ui.set_status(status=f"connected {mode}", queued=(tx_q.qsize() if tx_q is not None else 0))
    ui.write_info(f"[*] connected [{mode}] (delay={delay_ms}ms)", kind="meta")
    if tx_q is not None and not has_out:
        ui.write_info("[!] device has no EP 0x02 OUT endpoint; shell input disabled", kind="warn")

    # Keep EP_IN read timeout generous (250 ms) in shell mode as well so we do
    # not cancel/resubmit bulk IN URBs 40 times/s; a dedicated TX thread drains
    # tx_q without coupling shell latency to EP_IN timeouts.
    read_timeout = 250
    delay_s = max(0, delay_ms) / 1000.0
    match_buf = ""
    session_stop = threading.Event()
    ep_lock = threading.Lock()
    tx_state: dict[str, object] = {"err": None, "phase": "EP 0x02 write", "done": False}

    def _clear_ep_halt(ep: int) -> bool:
        try:
            with ep_lock:
                dev.clear_halt(ep)
            return True
        except usb.core.USBError:
            return False

    def _tx_worker() -> None:
        assert tx_q is not None
        next_tx_at = 0.0
        batch_done_at: float | None = None
        while not stop_event.is_set() and not session_stop.is_set():
            now = time.monotonic()
            if deadline is not None and now >= deadline:
                session_stop.set()
                return
            cmd = None
            if now >= next_tx_at:
                try:
                    cmd = tx_q.get_nowait()
                except queue.Empty:
                    cmd = None
            if cmd is not None:
                ui.set_status(queued=tx_q.qsize())
                if cmd.startswith(":sleep "):
                    try:
                        ms = max(0, int(cmd.split(None, 1)[1]))
                    except (IndexError, ValueError):
                        ui.write_info(f"[!] bad :sleep directive: {cmd}", kind="warn")
                        ms = 0
                    ui.write_info(f"[console] sleep {ms}ms", kind="meta")
                    next_tx_at = now + (ms / 1000.0)
                    batch_done_at = None
                elif cmd == ":help":
                    _print_local_help(ui)
                elif cmd == ":clear":
                    ui.clear_log()
                elif cmd in (":quit", ":exit"):
                    tx_state["done"] = True
                    stop_event.set()
                    session_stop.set()
                    return
                else:
                    payload = (cmd + "\n").encode("utf-8", errors="replace")
                    for off in range(0, len(payload), 64):
                        chunk_out = payload[off:off + 64]
                        for attempt in range(2):
                            try:
                                dev.write(EP_OUT, chunk_out, timeout=1000)
                                break
                            except usb.core.USBError as e:
                                if getattr(e, "errno", None) == 32 and attempt == 0:
                                    ui.write_info("[!] EP 0x02 write EPIPE, clearing halt", kind="warn")
                                    if _clear_ep_halt(EP_OUT):
                                        continue
                                # Re-queue unsent command on transient drop.
                                tx_q.put(cmd)
                                tx_state["err"] = e
                                tx_state["phase"] = "EP 0x02 write"
                                session_stop.set()
                                return
                    ui.write_info(f">>> {cmd}", kind="tx")
                    next_tx_at = now + delay_s
                    batch_done_at = None
            elif exit_after_batch is not None and now >= next_tx_at:
                if batch_done_at is None:
                    batch_done_at = now
                elif (now - batch_done_at) >= exit_after_batch:
                    tx_state["done"] = True
                    session_stop.set()
                    return
            else:
                session_stop.wait(0.01)

    tx_thread: threading.Thread | None = None
    if tx_q is not None and has_out:
        tx_thread = threading.Thread(target=_tx_worker, daemon=True)
        tx_thread.start()

    in_epipe_retries = 0
    try:
        while not stop_event.is_set() and not session_stop.is_set():
            ui.poll_resize()
            now = time.monotonic()
            if deadline is not None and now >= deadline:
                ui.write_info("[!] --timeout reached before --until match", kind="warn")
                return True
            try:
                data = dev.read(EP_IN, 512, timeout=read_timeout)
                in_epipe_retries = 0
            except usb.core.USBTimeoutError:
                continue
            except usb.core.USBError as e:
                if getattr(e, "errno", None) == 32 and in_epipe_retries < 2:
                    in_epipe_retries += 1
                    ui.write_info(
                        f"[!] EP 0x81 read EPIPE ({in_epipe_retries}/2), clearing halt",
                        kind="warn",
                    )
                    if _clear_ep_halt(EP_IN):
                        continue
                raise usb.core.USBError(
                    f"EP 0x81 read: {e}",
                    error_code=getattr(e, "backend_error_code", None),
                    errno=getattr(e, "errno", None),
                ) from e
            if data:
                chunk = data.tobytes().decode("utf-8", errors="replace")
                ui.write_device_log(chunk)
                if until_re is not None:
                    match_buf = (match_buf + chunk)[-4096:]
                    if until_re.search(match_buf):
                        ui.write_info(f"[*] matched --until /{until_re.pattern}/", kind="meta")
                        return True
    finally:
        session_stop.set()
        if tx_thread is not None:
            tx_thread.join(timeout=1.2)

    if tx_state["err"] is not None:
        e = tx_state["err"]
        raise usb.core.USBError(
            f"{tx_state['phase']}: {e}",
            error_code=getattr(e, "backend_error_code", None),
            errno=getattr(e, "errno", None),
        ) from e
    return bool(tx_state["done"])


def main() -> int:
    ap = argparse.ArgumentParser(
        description="CatFishOS USB log reader and split-screen interactive shell"
    )
    ap.add_argument(
        "-i", "--shell", action="store_true",
        help="enable interactive shell (split-screen ANSI console on TTY)",
    )
    ap.add_argument(
        "--plain", action="store_true",
        help="disable split-screen ANSI UI (use plain scrolling stdout)",
    )
    ap.add_argument(
        "--exec", dest="exec_cmds", action="append", default=[],
        help="command(s) to send on connect (separated by ';' or newline); repeatable",
    )
    ap.add_argument(
        "--script", type=str, default=None,
        help="file with commands to send on connect (skips blanks and '# ...' comments)",
    )
    ap.add_argument(
        "--delay-ms", type=int, default=40,
        help="delay between queued commands in ms (default: 40)",
    )
    ap.add_argument(
        "--wait", type=float, default=1.0,
        help="seconds to keep reading logs after --exec/--script without -i (default: 1.0)",
    )
    ap.add_argument(
        "--until", dest="until_pat", type=str, default=None,
        help="stop immediately when incoming device logs match this regex",
    )
    ap.add_argument(
        "--timeout", type=float, default=0.0,
        help="max seconds to wait for --until (0 = no extra cap)",
    )
    ap.add_argument(
        "--log-file", type=str, default=None,
        help="append raw device logs and echoed commands to a file",
    )
    args = ap.parse_args()

    until_re: re.Pattern | None = None
    if args.until_pat:
        try:
            until_re = re.compile(args.until_pat)
        except re.error as e:
            print(f"[-] invalid --until regex: {e}", file=sys.stderr)
            return 1
    deadline = (time.monotonic() + args.timeout) if args.timeout > 0.0 else None

    batch_cmds: list[str] = []
    for entry in args.exec_cmds:
        batch_cmds.extend(parse_batch_lines(entry, split_semicolon=True))
    if args.script:
        try:
            with open(args.script, "r", encoding="utf-8") as fp:
                batch_cmds.extend(parse_batch_lines(fp.read(), split_semicolon=False))
        except OSError as e:
            print(f"[-] cannot read --script {args.script}: {e}", file=sys.stderr)
            return 1

    want_tx = args.shell or bool(batch_cmds)
    use_split = (
        args.shell
        and not args.plain
        and _HAS_TERMIOS
        and sys.stdin.isatty()
        and sys.stdout.isatty()
    )

    tx_q: queue.Queue | None = queue.Queue() if want_tx else None
    if tx_q is not None:
        for cmd in batch_cmds:
            tx_q.put(cmd)

    exit_after_batch: float | None = None
    if batch_cmds and not args.shell:
        exit_after_batch = max(0.0, args.wait)

    stop_event = threading.Event()
    ui = ConsoleUI(split_screen=use_split, log_file=args.log_file)
    ui.start()

    input_thread: threading.Thread | None = None
    if args.shell and tx_q is not None:
        if use_split:
            reader = SplitInputReader(
                ui=ui,
                tx_q=tx_q,
                stop_event=stop_event,
                on_local_cmd=lambda _c: _print_local_help(ui),
            )
            input_thread = threading.Thread(target=reader.run, daemon=True)
            input_thread.start()
        else:
            input_thread = _start_plain_stdin_thread(tx_q, ui, stop_event)

    try:
        if batch_cmds:
            ui.set_status(queued=tx_q.qsize() if tx_q is not None else 0)
            ui.write_info(f"[*] queued {len(batch_cmds)} startup command(s)", kind="meta")
        ui.write_info("[*] waiting for CatFishOS USB log device 058b:0041 ...", kind="meta")
        while not stop_event.is_set():
            dev = find_device(stop_event)
            if dev is None:
                break
            try:
                done = stream(
                    dev=dev,
                    ui=ui,
                    tx_q=tx_q,
                    stop_event=stop_event,
                    delay_ms=args.delay_ms,
                    exit_after_batch=exit_after_batch,
                    until_re=until_re,
                    deadline=deadline,
                )
                if done:
                    break
            except usb.core.USBError as e:
                if getattr(e, "errno", None) == 16:  # EBUSY
                    ui.set_status(status="EBUSY, retrying...")
                    ui.write_info(
                        "[!] device present but interface busy (EBUSY): a kernel "
                        "driver bound it or another tool holds 058b:0041. "
                        "Check: lsusb -v -d 058b:0041 | grep Driver; retrying...",
                        kind="warn",
                    )
                else:
                    ui.set_status(status="reconnecting...")
                    ui.write_info(
                        f"[*] device gone ({e}), waiting for re-enumeration ...",
                        kind="meta",
                    )
            finally:
                try:
                    usb.util.dispose_resources(dev)
                except Exception:
                    pass
            if not stop_event.is_set():
                stop_event.wait(0.25)
    except KeyboardInterrupt:
        stop_event.set()
    finally:
        stop_event.set()
        if input_thread is not None:
            input_thread.join(timeout=0.3)
        ui.stop()
    return 0


if __name__ == "__main__":
    sys.exit(main())
