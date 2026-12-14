"""qemu_vm.py - drive a headless QEMU running jOS for end-to-end tests.

The VM is controlled over QMP (synchronous JSON), so typing keys and reading
the 80x25 VGA text buffer are deterministic enough for tests.
"""
from __future__ import annotations

import json
import os
import shutil
import socket
import subprocess
import tempfile
import time
from types import TracebackType
from typing import Callable

VGA_TEXT_ADDR = 0xB8000
VGA_COLUMNS = 80
VGA_ROWS = 25
VGA_BYTES = VGA_COLUMNS * VGA_ROWS * 2
KEY_DELAY_S = 0.03
SOCKET_WAIT_S = 10.0
POLL_S = 0.05
# QEMU key names for the characters jOS's US keyboard map understands.
SPECIAL_KEYS = {
    " ": "spc", "\n": "ret", "\b": "backspace", ".": "dot", "-": "minus", "/": "slash",
    "=": "equal", ",": "comma", ";": "semicolon", "'": "apostrophe", "`": "grave_accent",
    "[": "bracket_left", "]": "bracket_right", "\\": "backslash",
}
# Symbols typed with shift, by the key that produces them.
SHIFTED_KEYS = {
    "!": "1", "@": "2", "#": "3", "$": "4", "%": "5", "^": "6", "&": "7", "*": "8",
    "(": "9", ")": "0", "_": "minus", "+": "equal", "{": "bracket_left",
    "}": "bracket_right", ":": "semicolon", '"': "apostrophe", "~": "grave_accent",
    "|": "backslash", "<": "comma", ">": "dot", "?": "slash",
}


class QmpError(RuntimeError):
    pass


class Qmp:
    def __init__(self, path: str) -> None:
        self._sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self._sock.connect(path)
        self._buf = b""
        self._read()  # greeting
        self.command("qmp_capabilities")

    def _read(self) -> dict:
        while b"\n" not in self._buf:
            chunk = self._sock.recv(65536)
            if not chunk:
                raise QmpError("QMP connection closed")
            self._buf += chunk
        line, self._buf = self._buf.split(b"\n", 1)
        return json.loads(line)

    def command(self, name: str, **arguments: object) -> object:
        message: dict = {"execute": name}
        if arguments:
            message["arguments"] = arguments
        self._sock.sendall(json.dumps(message).encode() + b"\n")
        while True:
            reply = self._read()
            if "error" in reply:
                raise QmpError(f"{name}: {reply['error']}")
            if "return" in reply:
                return reply["return"]

    def close(self) -> None:
        self._sock.close()


def key_name(ch: str) -> str:
    if ch in SPECIAL_KEYS:
        return SPECIAL_KEYS[ch]
    if ch in SHIFTED_KEYS:
        return "shift-" + SHIFTED_KEYS[ch]
    if ch.isascii() and ch.isupper():
        return "shift-" + ch.lower()
    if ch.isascii() and ch.isalnum():
        return ch
    raise ValueError(f"no key for {ch!r}")


class QemuVM:
    """A jOS VM. Use as a context manager so QEMU is always shut down."""

    def __init__(self, image: str, memory_mb: int = 1024,
                 cpu: str = "qemu64,+pdpe1gb", snapshot: bool = True) -> None:
        """With snapshot (the default) the guest's disk writes are thrown away
        when QEMU exits; without it they go to image."""
        self._image = image
        self._snapshot = snapshot
        self._memory_mb = memory_mb
        self._cpu = cpu
        self._tmp = ""
        self._proc: subprocess.Popen[bytes] | None = None
        self._qmp: Qmp | None = None

    def __enter__(self) -> QemuVM:
        self._tmp = tempfile.mkdtemp(prefix="jos-e2e-")
        qmp_path = os.path.join(self._tmp, "qmp.sock")
        drive = f"file={self._image},format=raw" + (",snapshot=on" if self._snapshot else "")
        self._proc = subprocess.Popen(
            ["qemu-system-x86_64", "-drive", drive,
             "-m", str(self._memory_mb), "-cpu", self._cpu, "-display", "none",
             "-no-reboot", "-qmp", f"unix:{qmp_path},server,nowait"],
            stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
        deadline = time.monotonic() + SOCKET_WAIT_S
        while not os.path.exists(qmp_path):
            if self._proc.poll() is not None or time.monotonic() > deadline:
                stderr = self._proc.stderr.read().decode() if self._proc.stderr else ""
                raise RuntimeError(f"QEMU did not start: {stderr}")
            time.sleep(POLL_S)
        self._qmp = Qmp(qmp_path)
        return self

    def __exit__(self, exc_type: type[BaseException] | None, exc: BaseException | None,
                 tb: TracebackType | None) -> None:
        try:
            if self._qmp is not None:
                self._qmp.command("quit")
                self._qmp.close()
        except (OSError, QmpError):
            pass
        if self._proc is not None:
            try:
                self._proc.wait(timeout=5)
            except subprocess.TimeoutExpired:
                self._proc.kill()
                self._proc.wait()
            if self._proc.stderr is not None:
                self._proc.stderr.close()
        shutil.rmtree(self._tmp, ignore_errors=True)

    def _command(self, name: str, **arguments: object) -> object:
        if self._qmp is None:
            raise RuntimeError("VM is not running")
        return self._qmp.command(name, **arguments)

    def type(self, text: str) -> None:
        for ch in text:
            self._command("human-monitor-command", **{"command-line": "sendkey " + key_name(ch)})
            time.sleep(KEY_DELAY_S)

    def screen(self) -> list[str]:
        dump = os.path.join(self._tmp, "vga.bin")
        self._command("pmemsave", val=VGA_TEXT_ADDR, size=VGA_BYTES, filename=dump)
        with open(dump, "rb") as fh:
            data = fh.read()
        rows = []
        for row in range(VGA_ROWS):
            chars = data[row * VGA_COLUMNS * 2:(row + 1) * VGA_COLUMNS * 2:2]
            rows.append("".join(chr(c) if 32 <= c < 127 else " " for c in chars).rstrip())
        return rows

    def screen_lines(self) -> list[str]:
        """Screen rows without trailing blank rows."""
        lines = self.screen()
        while lines and not lines[-1]:
            lines.pop()
        return lines

    def screen_text(self) -> str:
        return "\n".join(self.screen_lines())

    def _wait(self, done: Callable[[list[str]], bool], what: str, timeout: float) -> list[str]:
        deadline = time.monotonic() + timeout
        while True:
            lines = self.screen_lines()
            if done(lines):
                return lines
            if time.monotonic() > deadline:
                screen = "\n".join(lines)
                raise AssertionError(f"timed out waiting for {what}; screen:\n{screen}")
            time.sleep(POLL_S * 4)

    def wait_for(self, text: str, timeout: float = 10.0) -> str:
        lines = self._wait(lambda ls: text in "\n".join(ls), repr(text), timeout)
        return "\n".join(lines)

    def wait_for_prompt(self, timeout: float = 10.0) -> None:
        self._wait(lambda ls: bool(ls) and ls[-1] == PROMPT, "the shell prompt", timeout)

    def run_command(self, command: str, timeout: float = 10.0) -> list[str]:
        """Run a shell command and return the lines it printed.

        Waits for the echoed command before pressing Enter, so the prompt
        seen afterwards is always the new one.
        """
        if not command.strip():
            raise ValueError("blank commands have no echo to wait for; use type()")
        echo = f"{PROMPT} {command}".rstrip()
        self.type(command)
        self._wait(lambda ls: bool(ls) and ls[-1] == echo, repr(echo), timeout)
        self.type("\n")
        lines = self._wait(lambda ls: bool(ls) and ls[-1] == PROMPT, "the next prompt", timeout)
        starts = [i for i, line in enumerate(lines[:-1]) if line == echo]
        first = starts[-1] + 1 if starts else 0
        return lines[first:-1]


PROMPT = "[jsh ]$"
