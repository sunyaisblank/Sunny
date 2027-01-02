"""One interface to every reading engine: a separate installed program, run by command.

The engines are not imported, linked or copied. Success is judged by the file they write, never by
their exit code. Each run gets a private copy of its input and an empty output folder.
"""

from __future__ import annotations

import os
import re
import shutil
import signal
import subprocess
import sys
from pathlib import Path

from . import mxml
from .common import file_lock

# What an engine prints when the machine, not the page, was the trouble.
PASSING = re.compile(
    r"out of memory|CUDA_ERROR|CUDA failure|cudaMalloc|failed to allocate|BFCArena|std::bad_alloc"
    r"|MemoryError|ResourceExhausted|DXGI_ERROR|paging file is too small|OutOfMemoryError",
    re.IGNORECASE,
)


class Unavailable(RuntimeError):
    """The engine could not be started: nothing is concluded about the page."""


def available(cfg, name: str) -> bool:
    spec = cfg["engines"].get(name)
    return bool(spec) and bool(shutil.which(spec["command"][0]))


def run(cfg, name: str, source: Path, folder: Path, say=None) -> dict:
    """Read one page. Returns {ok, output, log, reason}; output is a checked MusicXML root or None."""
    spec = cfg["engines"][name]
    if not available(cfg, name):
        raise Unavailable(f"engine '{name}' is not installed at the configured command")
    shutil.rmtree(folder, ignore_errors=True)
    inbox, out = folder / "in", folder / "out"
    inbox.mkdir(parents=True)
    out.mkdir()
    private = inbox / ("page" + source.suffix)
    shutil.copyfile(source, private)
    command = [
        a.replace("{input}", str(private)).replace("{outdir}", str(out)) for a in spec["command"]
    ]
    command[0] = shutil.which(command[0]) or command[0]
    env = {**os.environ, "PYTHONUTF8": "1", **spec.get("env", {})}
    env.pop("PYTHONPATH", None)
    env.update(spec.get("env", {}))
    log = folder / "log.txt"
    held = say and (lambda: say(f"  waiting: another job holds the GPU lock ({cfg.gpu_lock()})"))
    with file_lock(cfg.gpu_lock(), wait=6 * 3600, waiting=held), open(log, "wb") as sink:
        hung = _execute(command, env, out, sink, spec.get("timeout", 900))
    found = sorted(
        (
            f
            for d in (out, inbox)
            for f in d.rglob("*")
            if f.suffix.lower() in (".mxl", ".musicxml")
        ),
        key=lambda f: [int(t) if t.isdigit() else t for t in re.split(r"(\d+)", f.name)],
    )
    text = log.read_text(errors="replace")
    roots, problem = [], ""
    for f in found:
        try:
            roots.append(mxml.parse(f.read_bytes()))
        except (mxml.BadScore, OSError) as e:
            problem = str(e)
    if not roots:
        reason = (
            f"timed out after {spec.get('timeout', 900)} s"
            if hung
            else problem or "no score written"
        )
        transient = bool(PASSING.search(text))
        if transient:
            reason = "out of memory or graphics device error"
        return dict(ok=False, output=None, log=text, reason=reason, transient=transient)
    output = mxml.join(roots) if len(roots) > 1 else roots[0]
    return dict(ok=True, output=output, log=text, reason="", transient=False)


def _execute(command, env, cwd, sink, timeout) -> bool:
    """Run to the end or kill the whole process tree. True when it had to be killed."""
    options = {}
    if os.name == "nt":
        options["creationflags"] = (
            subprocess.BELOW_NORMAL_PRIORITY_CLASS | subprocess.CREATE_NEW_PROCESS_GROUP
        )
    else:
        options["start_new_session"] = True
    try:
        process = subprocess.Popen(
            command,
            cwd=cwd,
            env=env,
            stdout=sink,
            stderr=subprocess.STDOUT,
            stdin=subprocess.DEVNULL,
            **options,
        )
    except OSError as e:
        raise Unavailable(f"engine could not be started: {e.strerror}") from None
    job = _job(process) if os.name == "nt" else None
    try:
        process.wait(timeout)
        return False
    except subprocess.TimeoutExpired:
        return True
    finally:
        _kill_tree(process, job)


def _job(process):
    """A Windows job holding the engine and its children; closing it ends them all."""
    import ctypes
    from ctypes import wintypes

    class Basic(ctypes.Structure):
        _fields_ = [
            ("a", ctypes.c_int64),
            ("b", ctypes.c_int64),
            ("LimitFlags", wintypes.DWORD),
            ("c", ctypes.c_size_t),
            ("d", ctypes.c_size_t),
            ("e", wintypes.DWORD),
            ("f", ctypes.c_size_t),
            ("g", wintypes.DWORD),
            ("h", wintypes.DWORD),
        ]

    class Extended(ctypes.Structure):
        _fields_ = [
            ("Basic", Basic),
            ("Io", ctypes.c_uint64 * 6),
            ("p", ctypes.c_size_t),
            ("j", ctypes.c_size_t),
            ("pp", ctypes.c_size_t),
            ("pj", ctypes.c_size_t),
        ]

    k32 = ctypes.WinDLL("kernel32", use_last_error=True)
    k32.CreateJobObjectW.restype = wintypes.HANDLE
    k32.SetInformationJobObject.argtypes = [
        wintypes.HANDLE,
        ctypes.c_int,
        ctypes.c_void_p,
        wintypes.DWORD,
    ]
    k32.AssignProcessToJobObject.argtypes = [wintypes.HANDLE, wintypes.HANDLE]
    k32.CloseHandle.argtypes = [wintypes.HANDLE]
    job = k32.CreateJobObjectW(None, None)
    info = Extended()
    info.Basic.LimitFlags = 0x2000  # kill on close: also when this process dies
    k32.SetInformationJobObject(job, 9, ctypes.byref(info), ctypes.sizeof(info))
    k32.AssignProcessToJobObject(job, int(process._handle))
    return lambda: k32.CloseHandle(job)


def _kill_tree(process, job):
    if job:
        job()
    elif sys.platform != "win32":
        try:
            os.killpg(process.pid, signal.SIGKILL)
        except (ProcessLookupError, PermissionError):
            pass
    if process.poll() is None:
        process.kill()
    process.wait()
