"""Read-only: the site of the running game (8bc760ee0dcf) from the main loop's own frame: a return address into the
main loop (0x969D30..0x98285E) on the main thread's stack gives its rsp, and the site is (rsp + 0x1B0AF) & ~31, as the
loop computes it (r14). Prints the site's machine list and the one you drive.  py -3 live_frame.py"""
import ctypes
import ctypes.wintypes as wt
import os
import struct
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), 're'))
from scan_wheels import Proc, find_pid  # noqa: E402

LOOP_LO, LOOP_HI = 0x969D30, 0x98285E
SITE_MACHINES, SITE_SEAT, SITE_PLAYER = 0x15760, 0x15B5C, 0x15C14


def thread_stacks(pid, p):
    k32 = ctypes.WinDLL('kernel32')
    nt = ctypes.WinDLL('ntdll')

    class TE(ctypes.Structure):
        _fields_ = [('dwSize', wt.DWORD), ('cntUsage', wt.DWORD), ('th32ThreadID', wt.DWORD), ('th32OwnerProcessID', wt.DWORD),
                    ('tpBasePri', ctypes.c_long), ('tpDeltaPri', ctypes.c_long), ('dwFlags', wt.DWORD)]

    class TBI(ctypes.Structure):
        _fields_ = [('ExitStatus', ctypes.c_long), ('TebBaseAddress', ctypes.c_void_p), ('UniqueProcess', ctypes.c_void_p),
                    ('UniqueThread', ctypes.c_void_p), ('AffinityMask', ctypes.c_size_t), ('Priority', ctypes.c_long),
                    ('BasePriority', ctypes.c_long)]
    k32.CreateToolhelp32Snapshot.restype = wt.HANDLE
    k32.OpenThread.restype = wt.HANDLE
    snap = k32.CreateToolhelp32Snapshot(4, 0)
    te = TE()
    te.dwSize = ctypes.sizeof(TE)
    ok = k32.Thread32First(snap, ctypes.byref(te))
    while ok:
        if te.th32OwnerProcessID == pid:
            h = k32.OpenThread(0x0040, False, te.th32ThreadID)
            tbi = TBI()
            if h and nt.NtQueryInformationThread(wt.HANDLE(h), 0, ctypes.byref(tbi), ctypes.sizeof(tbi), None) == 0:
                teb = p.read(tbi.TebBaseAddress, 0x20)
                if teb:
                    base, limit = struct.unpack_from('<QQ', teb, 8)
                    yield te.th32ThreadID, limit, base
        ok = k32.Thread32Next(snap, ctypes.byref(te))


def find_site(p, pid):
    for tid, lo, hi in thread_stacks(pid, p):
        data = p.read(lo, hi - lo)
        if not data:
            continue
        for o in range(0, len(data) - 8, 8):
            v = struct.unpack_from('<Q', data, o)[0]
            if p.base + LOOP_LO < v < p.base + LOOP_HI:
                rsp = lo + o + 8
                site = (rsp + 0x1B0AF) & ~31
                yield tid, v - p.base, rsp, site


def machines(p, site):
    # on 8bc760ee0dcf the list is {data, count, capacity}, not the begin/end pair of the builds before it
    data, n, cap = struct.unpack('<QQQ', p.read(site + SITE_MACHINES, 24))
    seat, = struct.unpack('<i', p.read(site + SITE_SEAT, 4))
    player, = struct.unpack('<i', p.read(site + SITE_PLAYER, 4))
    ok = data and 0 < n <= cap <= 4096
    ms = struct.unpack(f'<{n}Q', p.read(data, n * 8)) if ok else ()
    return ms, seat, player


if __name__ == '__main__':
    pid = find_pid()
    p = Proc(pid)
    for tid, ret, rsp, site in find_site(p, pid):
        try:
            ms, seat, player = machines(p, site)
        except (TypeError, struct.error):
            ms, seat, player = (), None, None
        vts = [struct.unpack('<Q', p.read(m, 8) or b'\0' * 8)[0] - p.base for m in ms]
        print(f'thread {tid}: return {ret:#x} at rsp {rsp:#x} -> site {site:#x}: {len(ms)} machines, seat {seat}, player {player}')
        for i, (m, vt) in enumerate(zip(ms, vts)):
            print(f'   #{i:3d} {m:#x} vt {vt:#x}{"  <== driven" if i == seat else ""}')
