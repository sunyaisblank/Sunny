"""Observe, kill or answer an unmodified process at its file-system calls.

A debugger breakpoint stops the process on entry to a Win32 call, so every
event is the exact boundary between the preceding step and the named one. The
production executable needs no test hook, and termination is a real process kill. Substitutions
give the process the Win32 answers of a full disk or another volume in place of the call.
"""

from __future__ import annotations

import ctypes
import threading
from collections.abc import Callable
from ctypes import wintypes
from pathlib import Path

BREAKPOINT, SINGLE_STEP = 0x80000003, 0x80000004
CONTINUE, NOT_HANDLED = 0x00010002, 0x80010001
EXCEPTION, CREATE_THREAD, CREATE_PROCESS, EXIT_THREAD, EXIT_PROCESS, LOAD_DLL = 1, 2, 3, 4, 5, 6
CONTEXT_CONTROL_INTEGER = 0x00100003
FILE_DISPOSITION_INFO, FILE_RENAME_INFO_EX = 4, 22
FILE_TYPE_DISK, ERROR_DISK_FULL = 1, 112


class _ExceptionRecord(ctypes.Structure):
    _fields_ = [
        ("code", wintypes.DWORD),
        ("flags", wintypes.DWORD),
        ("record", ctypes.c_void_p),
        ("address", ctypes.c_void_p),
    ]


class _ThreadInfo(ctypes.Structure):
    _fields_ = [("thread", wintypes.HANDLE), ("local", ctypes.c_void_p)]


class _ProcessInfo(ctypes.Structure):
    _fields_ = [
        ("file", wintypes.HANDLE),
        ("process", wintypes.HANDLE),
        ("thread", wintypes.HANDLE),
        ("image", ctypes.c_void_p),
        ("debug_offset", wintypes.DWORD),
        ("debug_size", wintypes.DWORD),
        ("local", ctypes.c_void_p),
    ]


class _Detail(ctypes.Union):
    _fields_ = [
        ("exception", _ExceptionRecord),
        ("thread", _ThreadInfo),
        ("process", _ProcessInfo),
        ("file", wintypes.HANDLE),
        ("space", ctypes.c_ubyte * 160),
    ]


class _DebugEvent(ctypes.Structure):
    _fields_ = [
        ("code", wintypes.DWORD),
        ("process_id", wintypes.DWORD),
        ("thread_id", wintypes.DWORD),
        ("detail", _Detail),
    ]


class _Context:
    """The x64 CONTEXT record: 1232 bytes that must start on a 16-byte boundary."""

    FLAGS, EFLAGS, RAX, RCX, RDX, RSP, R8, RIP = 0x30, 0x44, 0x78, 0x80, 0x88, 0x98, 0xB8, 0xF8

    def __init__(self) -> None:
        self._storage = (ctypes.c_ubyte * (1232 + 16))()
        base = ctypes.addressof(self._storage)
        self.address = base + (-base % 16)
        self[self.FLAGS, ctypes.c_uint32] = CONTEXT_CONTROL_INTEGER

    def __getitem__(self, field):
        offset, kind = field
        return kind.from_address(self.address + offset).value

    def __setitem__(self, field, value) -> None:
        offset, kind = field
        kind.from_address(self.address + offset).value = value


def _api():
    kernel = ctypes.WinDLL("kernel32", use_last_error=True)
    pointer, handle, dword = ctypes.c_void_p, wintypes.HANDLE, wintypes.DWORD
    for name, arguments in {
        "WaitForDebugEvent": [pointer, dword],
        "ContinueDebugEvent": [dword, dword, dword],
        "GetThreadContext": [handle, pointer],
        "SetThreadContext": [handle, pointer],
        "ReadProcessMemory": [handle, pointer, pointer, ctypes.c_size_t, pointer],
        "WriteProcessMemory": [handle, pointer, pointer, ctypes.c_size_t, pointer],
        "FlushInstructionCache": [handle, pointer, ctypes.c_size_t],
        "TerminateProcess": [handle, wintypes.UINT],
        "CloseHandle": [handle],
        "DuplicateHandle": [handle, handle, handle, pointer, dword, wintypes.BOOL, dword],
        "GetFileType": [handle],
        "GetFinalPathNameByHandleW": [handle, wintypes.LPWSTR, dword, dword],
        "DebugActiveProcess": [dword],
    }.items():
        getattr(kernel, name).argtypes = arguments
    kernel.GetModuleHandleW.restype = handle
    kernel.GetProcAddress.restype = pointer
    kernel.GetProcAddress.argtypes = [handle, ctypes.c_char_p]
    kernel.GetCurrentProcess.restype = handle
    return kernel


class Boundaries:
    """Report each durable call beneath ``root``; terminate on entry to ``kill_at``."""

    CALLS = ("FlushFileBuffers", "SetFileInformationByHandle", "MoveFileExW", "WriteFile")

    def __init__(
        self,
        process_id: int,
        root: Path,
        report: Callable[[tuple[str, str]], None],
        kill_at: int | None = None,
    ) -> None:
        """Attach from a dedicated thread, which must own the whole debug session."""
        self._process_id, self._root = process_id, root.resolve()
        self._report, self._kill_at = report, kill_at
        self._count, self._temporary = 0, None
        self.killed: tuple[str, str] | None = None
        self.failure: BaseException | None = None
        self._ready = threading.Event()
        self._thread = threading.Thread(target=self._run, name="Boundary debugger", daemon=True)
        self._thread.start()
        assert self._ready.wait(10), "The debugger did not attach"
        if self.failure is not None:
            raise self.failure

    def join(self) -> None:
        """Wait for the observed process to end and surface any debugger fault."""
        self._thread.join(30)
        assert not self._thread.is_alive(), "The observed process did not end"
        if self.failure is not None:
            raise self.failure

    def _run(self) -> None:
        try:
            self._debug()
        except BaseException as error:
            self.failure = error
        finally:
            self._ready.set()

    def _check(self, result):
        if not result:
            raise ctypes.WinError(ctypes.get_last_error())
        return result

    def _debug(self) -> None:
        self._kernel = kernel = _api()
        # System libraries have one base address per boot, shared by x64 processes.
        library = kernel.GetModuleHandleW("kernelbase.dll")
        self._calls = {
            self._check(kernel.GetProcAddress(library, name.encode())): name for name in self.CALLS
        }
        self._original: dict[int, bytes] = {}
        self._stepping: dict[int, int] = {}
        self._locals: dict[int, int] = {}  # Each thread's environment block
        threads: dict[int, int] = {}
        self._check(kernel.DebugActiveProcess(self._process_id))
        event = _DebugEvent()
        while True:
            self._check(kernel.WaitForDebugEvent(ctypes.byref(event), 120_000))
            detail, status = event.detail, CONTINUE
            if event.code == CREATE_PROCESS:
                self._process = detail.process.process
                threads[event.thread_id] = detail.process.thread
                self._locals[event.thread_id] = detail.process.local
                if detail.process.file:
                    kernel.CloseHandle(detail.process.file)
                for address in self._calls:
                    self._original[address] = self._read(address, 1)
                    self._write(address, b"\xcc")
            elif event.code == CREATE_THREAD:
                threads[event.thread_id] = detail.thread.thread
                self._locals[event.thread_id] = detail.thread.local
            elif event.code == EXIT_THREAD:
                threads.pop(event.thread_id, None)
            elif event.code == LOAD_DLL and detail.file:
                kernel.CloseHandle(detail.file)
            elif event.code == EXCEPTION:
                status = self._exception(detail.exception, threads.get(event.thread_id), event)
                self._ready.set()  # The attach breakpoint follows every existing thread.
            ended = event.code == EXIT_PROCESS
            self._check(kernel.ContinueDebugEvent(event.process_id, event.thread_id, status))
            if ended:
                return

    def _exception(self, record: _ExceptionRecord, thread: int | None, event) -> int:
        address = record.address
        if record.code == SINGLE_STEP and event.thread_id in self._stepping:
            self._write(self._stepping.pop(event.thread_id), b"\xcc")
            return CONTINUE
        if record.code != BREAKPOINT:
            return NOT_HANDLED
        if address not in self._calls:
            return CONTINUE
        context = _Context()
        self._check(self._kernel.GetThreadContext(thread, context.address))
        boundary = self._describe(self._calls[address], context)
        if boundary is not None and self.killed is None:
            self._report(boundary)
            if self._count == self._kill_at:
                self.killed = boundary
                self._check(self._kernel.TerminateProcess(self._process, 99))
            self._count += 1
        if self.killed is None:
            answer = self._answer(self._calls[address], context)
            if answer is not None:
                self._return(thread, event.thread_id, context, *answer)
                return CONTINUE
        # Execute the original instruction once, then restore the breakpoint.
        self._write(address, self._original[address])
        context[context.RIP, ctypes.c_uint64] = address
        context[context.EFLAGS, ctypes.c_uint32] = context[context.EFLAGS, ctypes.c_uint32] | 0x100
        if self.killed is None:
            self._check(self._kernel.SetThreadContext(thread, context.address))
            self._stepping[event.thread_id] = address
        return CONTINUE

    def _answer(self, call: str, context: _Context) -> tuple[int, int] | None:
        """Return (result, last error) to answer this call here, or None to let it run."""
        return None

    def _return(self, thread, thread_id: int, context: _Context, result: int, error: int) -> None:
        """Leave the intercepted function at once, as its own return instruction would."""
        stack = context[context.RSP, ctypes.c_uint64]
        context[context.RIP, ctypes.c_uint64] = int.from_bytes(self._read(stack, 8), "little")
        context[context.RSP, ctypes.c_uint64] = stack + 8
        context[context.RAX, ctypes.c_uint64] = result
        # GetLastError reads LastErrorValue at 0x68 in the thread environment block.
        self._write(self._locals[thread_id] + 0x68, error.to_bytes(4, "little"))
        self._check(self._kernel.SetThreadContext(thread, context.address))

    def _describe(self, call: str, context: _Context) -> tuple[str, str] | None:
        first, second, third = (
            context[register, ctypes.c_uint64]
            for register in (context.RCX, context.RDX, context.R8)
        )
        if call == "MoveFileExW":
            return self._beneath("rename", self._text(second))
        if call == "WriteFile":
            # Only the held private temporary is asked for its name; naming a
            # pipe handle could wait for its peer.
            return self._beneath("write", self._path(first)) if first == self._temporary else None
        if call == "FlushFileBuffers":
            return self._beneath("flush", self._path(first))
        if second == FILE_DISPOSITION_INFO:
            discard = self._read(third, 1) != b"\0"
            self._temporary = first
            return self._beneath("discard" if discard else "retain", self._path(first))
        if second == FILE_RENAME_INFO_EX:
            self._temporary = None  # Windows may reuse the closed handle value.
            size = int.from_bytes(self._read(third + 16, 4), "little")
            return self._beneath("rename", self._read(third + 20, size).decode("utf-16-le"))
        return None

    def _beneath(self, action: str, name: str | None) -> tuple[str, str] | None:
        if name is None:
            return None
        path = Path(name.removeprefix("\\\\?\\"))
        if not path.is_relative_to(self._root):
            return None
        return action, path.relative_to(self._root).as_posix()

    def _path(self, handle: int) -> str | None:
        copy = wintypes.HANDLE()
        kernel = self._kernel
        if not kernel.DuplicateHandle(
            self._process, handle, kernel.GetCurrentProcess(), ctypes.byref(copy), 0, False, 2
        ):
            return None
        try:
            text = ctypes.create_unicode_buffer(32768)
            size = kernel.GetFinalPathNameByHandleW(copy, text, len(text), 0)
            return text.value if size else None
        finally:
            kernel.CloseHandle(copy)

    def _text(self, address: int) -> str:
        result = b""
        while (unit := self._read(address + len(result), 2)) != b"\0\0":
            result += unit
        return result.decode("utf-16-le")

    def _read(self, address: int, size: int) -> bytes:
        data = ctypes.create_string_buffer(size)
        self._check(self._kernel.ReadProcessMemory(self._process, address, data, size, None))
        return data.raw

    def _write(self, address: int, data: bytes) -> None:
        self._check(self._kernel.WriteProcessMemory(self._process, address, data, len(data), None))
        self._kernel.FlushInstructionCache(self._process, address, len(data))


class Substitutions(Boundaries):
    """Answer chosen file calls as a full disk or another volume would.

    ``full`` receives (action, path) for each write or flush beneath the root and
    returns True to refuse it with ERROR_DISK_FULL. ``drive_type`` and
    ``file_system`` replace what Windows reports about every volume.
    """

    CALLS = (*Boundaries.CALLS, "GetDriveTypeW", "GetVolumeInformationByHandleW")

    def __init__(self, process_id: int, root: Path) -> None:
        """Attach with every substitution off."""
        self.full: Callable[[str, str], bool] | None = None
        self.drive_type: int | None = None
        self.file_system: str | None = None
        self.refused: list[tuple[str, str]] = []
        super().__init__(process_id, root, lambda _: None)

    def _describe(self, call: str, context: _Context) -> tuple[str, str] | None:
        return super()._describe(call, context) if call in Boundaries.CALLS else None

    def _answer(self, call: str, context: _Context) -> tuple[int, int] | None:
        if call == "GetDriveTypeW" and self.drive_type is not None:
            return self.drive_type, 0
        if call == "GetVolumeInformationByHandleW" and self.file_system is not None:
            # The seventh argument: return address, 32 bytes of home space, then the fifth.
            name = self._read(context[context.RSP, ctypes.c_uint64] + 0x38, 8)
            text = (self.file_system + "\0").encode("utf-16-le")
            self._write(int.from_bytes(name, "little"), text)
            return 1, 0
        if self.full is None or call not in ("WriteFile", "FlushFileBuffers"):
            return None
        action = "write" if call == "WriteFile" else "flush"
        target = self._beneath(action, self._disk_path(context[context.RCX, ctypes.c_uint64]))
        if target is None or not self.full(*target):
            return None
        self.refused.append(target)
        return 0, ERROR_DISK_FULL

    def _disk_path(self, handle: int) -> str | None:
        """Name only disk files; naming a pipe handle could wait for its peer."""
        copy, kernel = wintypes.HANDLE(), self._kernel
        if not kernel.DuplicateHandle(
            self._process, handle, kernel.GetCurrentProcess(), ctypes.byref(copy), 0, False, 2
        ):
            return None
        try:
            disk = kernel.GetFileType(copy) == FILE_TYPE_DISK
        finally:
            kernel.CloseHandle(copy)
        return self._path(handle) if disk else None
