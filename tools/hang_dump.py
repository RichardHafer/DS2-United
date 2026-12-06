"""Write a minidump of a running (hung) deadspace2.exe without killing it.

usage: python tools/hang_dump.py [pid] [out_dir]
"""
import ctypes as c
import os
import subprocess
import sys
import time
from ctypes import wintypes as w

k32 = c.WinDLL("kernel32", use_last_error=True)
dbg = c.WinDLL("dbghelp", use_last_error=True)
k32.OpenProcess.restype = w.HANDLE
k32.OpenProcess.argtypes = [w.DWORD, w.BOOL, w.DWORD]
k32.CreateFileW.restype = w.HANDLE
k32.CreateFileW.argtypes = [w.LPCWSTR, w.DWORD, w.DWORD, c.c_void_p, w.DWORD, w.DWORD, w.HANDLE]
dbg.MiniDumpWriteDump.argtypes = [w.HANDLE, w.DWORD, w.HANDLE, w.DWORD, c.c_void_p, c.c_void_p, c.c_void_p]
dbg.MiniDumpWriteDump.restype = w.BOOL


def find_pid():
    out = subprocess.run(["tasklist", "/fo", "csv", "/nh"], capture_output=True, text=True).stdout
    for line in out.splitlines():
        parts = [p.strip('"') for p in line.split('","')]
        if parts and parts[0].lower().startswith("deadspace2"):
            return int(parts[1])
    return None


pid = int(sys.argv[1]) if len(sys.argv) > 1 else find_pid()
out_dir = sys.argv[2] if len(sys.argv) > 2 else r"E:\DS1_Work\hang_dumps"
if not pid:
    sys.exit("deadspace2.exe is not running")
os.makedirs(out_dir, exist_ok=True)
path = os.path.join(out_dir, f"deadspace2.hang.{pid}.{time.strftime('%H%M%S')}.dmp")
proc = k32.OpenProcess(0x0400 | 0x0010 | 0x0040, False, pid)   # query, vm read, dup handle
if not proc:
    sys.exit(f"OpenProcess failed: {c.get_last_error()}")
fh = k32.CreateFileW(path, 0x40000000, 0, None, 2, 0x80, None)
if fh == w.HANDLE(-1).value:
    sys.exit(f"CreateFile failed: {c.get_last_error()}")
# full memory, handle data, thread info, unloaded modules
flags = 0x2 | 0x4 | 0x1000 | 0x20
ok = dbg.MiniDumpWriteDump(proc, pid, fh, flags, None, None, None)
err = c.get_last_error()
k32.CloseHandle(fh)
k32.CloseHandle(proc)
if not ok:
    sys.exit(f"MiniDumpWriteDump failed: {err}")
print(path, os.path.getsize(path) // (1024 * 1024), "MB")
