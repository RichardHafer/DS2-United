"""Print the 32 bit stacks of every thread of a running deadspace2.exe (WOW64), symbolised by module.

usage: python tools/live_stacks.py <pid> [map file for DS2United.asi]
"""
import ctypes as c, struct, sys, bisect
from ctypes import wintypes as w
k = c.WinDLL("kernel32", use_last_error=True)
psapi = c.WinDLL("psapi")
k.OpenProcess.restype = w.HANDLE
k.OpenThread.restype = w.HANDLE
k.ReadProcessMemory.argtypes = [w.HANDLE, c.c_void_p, c.c_void_p, c.c_size_t, c.POINTER(c.c_size_t)]
k.CreateToolhelp32Snapshot.restype = w.HANDLE
for _f in (k.Module32First, k.Module32Next, k.Thread32First, k.Thread32Next):
    _f.argtypes = [w.HANDLE, c.c_void_p]
k.OpenThread.argtypes = [w.DWORD, w.BOOL, w.DWORD]
k.Wow64GetThreadContext.argtypes = [w.HANDLE, c.c_void_p]
k.CloseHandle.argtypes = [w.HANDLE]
pid = int(sys.argv[1])
proc = k.OpenProcess(0x1F0FFF, False, pid)

class TE(c.Structure):
    _fields_ = [("size", w.DWORD), ("usage", w.DWORD), ("tid", w.DWORD), ("pid", w.DWORD), ("base", w.LONG), ("delta", w.LONG), ("flags", w.DWORD)]
class ME(c.Structure):
    _fields_ = [("size", w.DWORD), ("mid", w.DWORD), ("pid", w.DWORD), ("g", w.DWORD), ("p", w.DWORD), ("base", c.c_void_p), ("bsize", w.DWORD),
                ("h", w.HMODULE), ("name", c.c_char * 256), ("path", c.c_char * 260)]
mods = []
snap = k.CreateToolhelp32Snapshot(0x8 | 0x10, pid)
me = ME(); me.size = c.sizeof(ME)
ok = k.Module32First(snap, c.byref(me))
while ok:
    mods.append((me.base or 0, me.bsize, me.name.decode()))
    ok = k.Module32Next(snap, c.byref(me))
k.CloseHandle(snap)
def owner(a):
    for b, s, n in mods:
        if b <= a < b + s: return n, a - b
    return None
syms = []
if len(sys.argv) > 2:
    import re
    for line in open(sys.argv[2], errors="replace"):
        mm = re.match(r"\s*0001:[0-9a-fA-F]+\s+(\S+)\s+([0-9a-fA-F]{8})\s", line)
        if mm: syms.append((int(mm.group(2), 16), mm.group(1)))
    syms.sort()
skeys = [s[0] for s in syms]
asi = next((b for b, s, n in mods if n.lower() == "ds2united.asi"), None)
def sym(a, o):
    if o and o[0].lower() == "ds2united.asi" and syms:
        va = 0x10000000 + o[1]
        i = bisect.bisect_right(skeys, va) - 1
        if i >= 0: return f"{syms[i][1]}+{va - syms[i][0]:X}"
    return ""
def rd(a, n):
    b = c.create_string_buffer(n); d = c.c_size_t()
    k.ReadProcessMemory(proc, c.c_void_p(a), b, n, c.byref(d)); return b.raw[:d.value]
def iscall(ra):
    bb = rd(ra - 7, 7)
    if len(bb) < 7: return False
    if bb[2] == 0xE8: return True
    for k_ in (2, 3, 6, 7):
        x = bb[7 - k_:]
        if x[0] == 0xFF and ((x[1] >> 3) & 7) == 2: return True
    return False
snap = k.CreateToolhelp32Snapshot(0x4, 0)
te = TE(); te.size = c.sizeof(TE)
tids = []
ok = k.Thread32First(snap, c.byref(te))
while ok:
    if te.pid == pid: tids.append(te.tid)
    ok = k.Thread32Next(snap, c.byref(te))
buf = (c.c_ubyte * 716)()
for tid in tids:
    th = k.OpenThread(0x1FFFFF, False, tid)
    k.SuspendThread(th) if False else None
    struct.pack_into("<I", buf, 0, 0x10007)   # WOW64_CONTEXT_FULL
    if not k.Wow64GetThreadContext(th, buf):
        print(f"== {tid} no context ({c.get_last_error()})"); continue
    eip, = struct.unpack_from("<I", buf, 0xB8); esp, = struct.unpack_from("<I", buf, 0xC4)
    o = owner(eip)
    print(f"== thread {tid} eip {eip:08X} {o[0] + '+%X' % o[1] if o else '?'} {sym(eip, o)} esp {esp:08X}")
    st = rd(esp, 0x4000)
    shown = 0
    for i in range(0, len(st) - 3, 4):
        v, = struct.unpack_from("<I", st, i)
        o = owner(v)
        if o and iscall(v):
            print(f"   +{i:04X} {v:08X} {o[0]}+{o[1]:X} {sym(v, o)}"); shown += 1
            if shown >= 24: break
    k.CloseHandle(th)
