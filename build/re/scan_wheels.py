"""Finds Jolt wheel objects in the running game, read-only, to learn where the game keeps per-wheel physics.

  py -3 scan_wheels.py --radius 0.535 --width 0.5        (the [LAB] FMX: [wheels] radius and width)

1. WheelSettings: the floats mRadius, mWidth side by side (Jolt 5.6: WheelSettings + 0x88 / 0x8C).
2. Wheel objects: whatever points at a WheelSettings from its + 0x08 (Wheel::mSettings).
3. Their live fields at the Jolt 5.6 offsets, read twice, and who points at the wheels (the vehicle's wheel list).
Only reads memory (OpenProcess with query + read rights). Prints what it finds; changes nothing.
"""
from __future__ import annotations

import argparse
import ctypes
import ctypes.wintypes as wt
import math
import re
import struct
import sys
import time

PROCESS_QUERY_INFORMATION = 0x0400
PROCESS_VM_READ = 0x0010
MEM_COMMIT = 0x1000
MEM_PRIVATE = 0x20000
PAGE_READWRITE = 0x04
PAGE_GUARD = 0x100

k32 = ctypes.WinDLL('kernel32', use_last_error=True)
psapi = ctypes.WinDLL('psapi', use_last_error=True)


class MBI(ctypes.Structure):
    _fields_ = [('BaseAddress', ctypes.c_void_p), ('AllocationBase', ctypes.c_void_p), ('AllocationProtect', wt.DWORD),
                ('PartitionId', wt.WORD), ('RegionSize', ctypes.c_size_t), ('State', wt.DWORD), ('Protect', wt.DWORD),
                ('Type', wt.DWORD)]


k32.OpenProcess.restype = wt.HANDLE
k32.VirtualQueryEx.argtypes = [wt.HANDLE, ctypes.c_void_p, ctypes.POINTER(MBI), ctypes.c_size_t]
k32.VirtualQueryEx.restype = ctypes.c_size_t
k32.ReadProcessMemory.argtypes = [wt.HANDLE, ctypes.c_void_p, ctypes.c_void_p, ctypes.c_size_t,
                                  ctypes.POINTER(ctypes.c_size_t)]


def find_pid(name='dirttown.exe') -> int:
    arr = (wt.DWORD * 4096)()
    got = wt.DWORD()
    psapi.EnumProcesses(arr, ctypes.sizeof(arr), ctypes.byref(got))
    for pid in arr[:got.value // 4]:
        h = k32.OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ, False, pid)
        if not h:
            continue
        buf = ctypes.create_unicode_buffer(520)
        if psapi.GetModuleBaseNameW(h, None, buf, 520) and buf.value.lower() == name:
            k32.CloseHandle(h)
            return pid
        k32.CloseHandle(h)
    sys.exit('dirttown.exe is not running')


class Proc:
    def __init__(self, pid: int):
        self.h = k32.OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ, False, pid)
        if not self.h:
            sys.exit(f'cannot open process {pid}: {ctypes.get_last_error()}')
        mods = (ctypes.c_void_p * 1024)()
        need = wt.DWORD()
        psapi.EnumProcessModulesEx(self.h, mods, ctypes.sizeof(mods), ctypes.byref(need), 3)
        self.base = mods[0]
        info = (ctypes.c_uint64 * 3)()
        psapi.GetModuleInformation(self.h, ctypes.c_void_p(self.base), info, ctypes.sizeof(info))
        self.size = info[1] & 0xFFFFFFFF
        self._regions = None

    def in_exe(self, p: int) -> bool:
        return self.base <= p < self.base + self.size

    def read(self, addr: int, n: int) -> bytes | None:
        buf = ctypes.create_string_buffer(n)
        got = ctypes.c_size_t()
        if k32.ReadProcessMemory(self.h, ctypes.c_void_p(addr), buf, n, ctypes.byref(got)) and got.value == n:
            return buf.raw
        return None

    def regions(self):
        if self._regions is None:
            out, addr, mbi = [], 0, MBI()
            while addr < 0x7FFFFFFF0000:
                if not k32.VirtualQueryEx(self.h, ctypes.c_void_p(addr), ctypes.byref(mbi), ctypes.sizeof(mbi)):
                    break
                base, size = mbi.BaseAddress or 0, mbi.RegionSize
                if (mbi.State == MEM_COMMIT and mbi.Type == MEM_PRIVATE and mbi.Protect & 0xFF == PAGE_READWRITE
                        and not mbi.Protect & PAGE_GUARD):
                    out.append((base, size))
                addr = base + size
            self._regions = out
        return self._regions

    def readable(self, p: int) -> bool:
        for b, s in self.regions():
            if b <= p < b + s:
                return True
        return False

    def scan(self, pattern: bytes, align: int = 1, limit: int = 10000):
        hits = []
        rx = re.compile(re.escape(pattern))
        CH = 64 << 20
        for base, size in self.regions():
            off = 0
            while off < size:
                n = min(CH + len(pattern), size - off)
                data = self.read(base + off, n)
                if data:
                    for m in rx.finditer(data):
                        a = base + off + m.start()
                        if a % align == 0:
                            hits.append(a)
                            if len(hits) >= limit:
                                return hits
                off += CH
        return hits


def f32(b: bytes, o: int) -> float:
    return struct.unpack_from('<f', b, o)[0]


def u64(b: bytes, o: int) -> int:
    return struct.unpack_from('<Q', b, o)[0]


def v3(b: bytes, o: int) -> str:
    return '(' + ', '.join(f'{x:.3f}' for x in struct.unpack_from('<3f', b, o)) + ')'


def settings_text(p: Proc, s: int, b: bytes) -> str:
    return (f'vtable {"exe+" + hex(u64(b, 0) - p.base) if p.in_exe(u64(b, 0)) else hex(u64(b, 0))} refs {struct.unpack_from("<I", b, 8)[0]}'
            f'\n      position {v3(b, 0x10)} force point {v3(b, 0x20)} dir {v3(b, 0x30)} steer axis {v3(b, 0x40)}'
            f'\n      up {v3(b, 0x50)} fwd {v3(b, 0x60)} susp min {f32(b, 0x70):.3f} max {f32(b, 0x74):.3f} preload {f32(b, 0x78):.3f}'
            f'\n      spring mode {b[0x7C]} {f32(b, 0x80):.3f} damping {f32(b, 0x84):.3f} radius {f32(b, 0x88):.3f} width {f32(b, 0x8C):.3f} force point on {b[0x90]}'
            f'\n      WV? inertia {f32(b, 0xA0):.3f} ang damp {f32(b, 0xA4):.3f} max steer {math.degrees(f32(b, 0xA8)):.1f} deg'
            f' brake {f32(b, 0xE0):.0f} hand {f32(b, 0xE4):.0f}')


def wheel_text(p: Proc, w: int, b: bytes) -> str:
    lam = lambda o: f32(b, o + 60)
    return (f'susp len {f32(b, 0x20):.4f} contact body {struct.unpack_from("<I", b, 0x10)[0]:#x} pos {v3(b, 0x30)} '
            f'n {v3(b, 0x50)}\n      steer {math.degrees(f32(b, 0x88)):.2f} deg  w {f32(b, 0x8C):.3f} rad/s  angle {f32(b, 0x90):.3f}'
            f'  arb {f32(b, 0x84):.3f}  lambda susp {lam(0x94):.1f} up {lam(0xD4):.1f} long {lam(0x114):.1f} lat {lam(0x154):.1f}'
            f'\n      WV slip long {f32(b, 0x1A0):.4f} lat {f32(b, 0x1A4):.4f} fric {f32(b, 0x1A8):.3f}/{f32(b, 0x1AC):.3f} brake imp {f32(b, 0x1B0):.1f}')


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--radius', type=float, required=True)
    ap.add_argument('--width', type=float, required=True)
    ap.add_argument('--samples', type=int, default=2)
    a = ap.parse_args()
    p = Proc(find_pid())
    t0 = time.time()
    regs = p.regions()
    print(f'dirttown.exe base {p.base:#x} size {p.size:#x}; {len(regs)} private RW regions, '
          f'{sum(s for _, s in regs) / 1e9:.2f} GB')
    pat = struct.pack('<ff', a.radius, a.width)
    hits = p.scan(pat, align=4)
    print(f'radius/width pairs: {len(hits)} ({time.time() - t0:.1f} s)')
    settings = []
    for h in hits:
        s = h - 0x88
        b = p.read(s, 0x100)
        if not b:
            continue
        ok = s % 16 == 0 and p.in_exe(u64(b, 0)) and 0 <= f32(b, 0x70) <= f32(b, 0x74) < 5
        print(f'  {"WheelSettings" if ok else "other"} at {s:#x} (radius at {h:#x})')
        if ok:
            print('      ' + settings_text(p, s, b))
            settings.append(s)
        else:
            raw = p.read(h - 0x40, 0x80)
            if raw:
                print('      floats around: ' + ' '.join(f'{x:.3g}' for x in struct.unpack('<32f', raw)))
    wheels = []
    for s in settings:
        refs = p.scan(struct.pack('<Q', s), align=8, limit=200)
        for r in refs:
            w = r - 8
            b = p.read(w, 0x1C0)
            if b and p.in_exe(u64(b, 0)):
                wheels.append((w, s))
                print(f'  Wheel at {w:#x} (vtable exe+{u64(b, 0) - p.base:#x}) uses settings {s:#x}')
            else:
                print(f'  pointer to settings {s:#x} at {r:#x} (not a wheel: {hex(u64(b, 0)) if b else "unreadable"})')
    for k in range(a.samples):
        if k:
            time.sleep(0.5)
        print(f'--- sample {k + 1}')
        for w, s in wheels:
            b = p.read(w, 0x1C0)
            if b:
                print(f'  wheel {w:#x}: ' + wheel_text(p, w, b))
    # who holds the wheels: the vehicle's list of wheel pointers
    if wheels:
        first = wheels[0][0]
        lists = p.scan(struct.pack('<Q', first), align=8, limit=50)
        for l in lists:
            arr = p.read(l, 8 * 8)
            ptrs = [u64(arr, 8 * i) for i in range(8)] if arr else []
            known = {w for w, _ in wheels}
            run = 0
            for q in ptrs:
                if q in known:
                    run += 1
                else:
                    break
            print(f'  pointer to wheel {first:#x} at {l:#x}: {run} wheel pointers in a row')
            if run >= 2:
                owners = p.scan(struct.pack('<Q', l), align=8, limit=20)
                for o in owners:
                    hdr = p.read(o - 0x10, 0x18)
                    print(f'    list storage {l:#x} named at {o:#x}: size {u64(hdr, 0)} capacity {u64(hdr, 8)}')
                    ctx = p.read(o - 0x100, 0x200)
                    if ctx:
                        for i in range(0, 0x200, 8):
                            q = u64(ctx, i)
                            tag = 'exe+' + hex(q - p.base) if p.in_exe(q) else ''
                            if tag or (0x10000 < q < 0x7FFFFFFFFFFF and p.readable(q)):
                                print(f'      {o - 0x100 + i:#x} (owner{i - 0x100:+#x}): {q:#x} {tag}')
    print(f'done in {time.time() - t0:.1f} s')


if __name__ == '__main__':
    main()
