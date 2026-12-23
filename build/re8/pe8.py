"""Read-only look into dirttown.exe for the standalone Physics Lab (game 8bc760ee0dcf and later).

  py -3 -I pe8.py str "Debug##Default"            where a string is, and the code that refers to it (function starts)
  py -3 -I pe8.py callers 0x140123450             direct calls (E8) to a function, and the functions they sit in
  py -3 -I pe8.py pat "48 8b 05 ?? ?? ?? ?? 48 8b 09"   where a byte pattern is (?? = any byte)
  py -3 -I pe8.py func 0x140123456                the function (.pdata) an address sits in
  py -3 -I pe8.py dis 0x140123450 [0x140123600]   disassembly (dumpbin) of a range, or of the whole function
  py -3 -I pe8.py data 0x142000000 64             bytes of the file at an address (qwords too)

Addresses are virtual (0x140000000 + rva) or plain rvas. The game is found as --exe or DIRT_TOWN_EXE, else the Steam
library that holds Dirt Town (dtpaths.py)."""
import os
import re
import struct
import subprocess
import sys

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.dirname(HERE))


def game_exe():
    if '--exe' in sys.argv:
        i = sys.argv.index('--exe')
        p = sys.argv[i + 1]
        del sys.argv[i:i + 2]
        return p
    if os.environ.get('DIRT_TOWN_EXE'):
        return os.environ['DIRT_TOWN_EXE']
    import dtpaths
    return os.path.join(dtpaths.game_dir(), 'dirttown.exe')


class PE:
    def __init__(self, path):
        self.path = path
        self.d = open(path, 'rb').read()
        d = self.d
        pe = struct.unpack_from('<I', d, 0x3c)[0]
        nsec = struct.unpack_from('<H', d, pe + 6)[0]
        osz = struct.unpack_from('<H', d, pe + 20)[0]
        opt = pe + 24
        self.base = struct.unpack_from('<Q', d, opt + 24)[0]
        self.dirs = [struct.unpack_from('<II', d, opt + 112 + i * 8) for i in range(16)]
        self.secs = []
        o = opt + osz
        for i in range(nsec):
            name = d[o:o + 8].rstrip(b'\0').decode()
            vs, va, rs, ra = struct.unpack_from('<4I', d, o + 8)
            ch = struct.unpack_from('<I', d, o + 36)[0]
            self.secs.append((name, va, vs, ra, rs, ch))
            o += 40
        exc_rva, exc_size = self.dirs[3]
        self.pdata = np.frombuffer(d, dtype='<u4', count=exc_size // 4, offset=self.off(exc_rva)).reshape(-1, 3)
        self.text = [s for s in self.secs if s[0] == '.text'][0]

    def rva(self, a):
        return a - self.base if a >= self.base else a

    def off(self, rva):
        for n, va, vs, ra, rs, ch in self.secs:
            if va <= rva < va + max(vs, rs) and rva - va < rs:
                return ra + rva - va
        return None

    def off2rva(self, off):
        for n, va, vs, ra, rs, ch in self.secs:
            if ra <= off < ra + rs:
                return va + off - ra
        return None

    def sec_of(self, rva):
        for s in self.secs:
            if s[1] <= rva < s[1] + max(s[2], s[4]):
                return s[0]
        return '?'

    def func(self, rva):
        """(start, end) of the .pdata function that holds rva, following chained unwind info to the primary entry."""
        p = self.pdata
        i = np.searchsorted(p[:, 0], rva, side='right') - 1
        if i < 0 or not (p[i, 0] <= rva < p[i, 1]):
            return None
        s, e, u = (int(x) for x in p[i])
        # chained unwind info (flag 4): the primary function's runtime function follows the codes
        for _ in range(8):
            uo = self.off(u & ~1)
            if uo is None:
                break
            vf = self.d[uo]
            if not (vf >> 3) & 4:
                break
            n = self.d[uo + 2]
            co = uo + 4 + ((n + 1) & ~1) * 2
            s2, e2, u2 = struct.unpack_from('<III', self.d, co)
            s, u = s2, u2
        return s, e

    def rip_xrefs(self, target_rva):
        """Code places whose rip-relative disp32 lands on target (any instruction shape: disp at i, next at i + 4 + k)."""
        name, va, vs, ra, rs, ch = self.text
        code = np.frombuffer(self.d, dtype=np.uint8, count=rs, offset=ra)
        n = rs - 4
        disp = code[:n].astype(np.int64) | (code[1:n + 1].astype(np.int64) << 8) | (code[2:n + 2].astype(np.int64) << 16) | (code[3:n + 3].astype(np.int64) << 24)
        disp = np.where(disp >= 1 << 31, disp - (1 << 32), disp)
        pos = np.arange(n, dtype=np.int64) + va
        out = []
        for k in (0, 1, 2, 4):          # disp then 0, 1, 2 or 4 bytes of immediate before the next instruction
            hit = np.nonzero(pos + 4 + k + disp == target_rva)[0]
            for h in hit:
                out.append((int(pos[h]), k))
        return sorted(set(out))

    def callers(self, target_rva):
        name, va, vs, ra, rs, ch = self.text
        code = np.frombuffer(self.d, dtype=np.uint8, count=rs, offset=ra)
        n = rs - 5
        e8 = np.nonzero(code[:n] == 0xE8)[0]
        disp = code[e8 + 1].astype(np.int64) | (code[e8 + 2].astype(np.int64) << 8) | (code[e8 + 3].astype(np.int64) << 16) | (code[e8 + 4].astype(np.int64) << 24)
        disp = np.where(disp >= 1 << 31, disp - (1 << 32), disp)
        at = e8.astype(np.int64) + va
        hit = np.nonzero(at + 5 + disp == target_rva)[0]
        return [int(at[h]) for h in hit]

    def pattern(self, pat, section='.text'):
        bs = pat.split()
        rx = b''.join(b'.' if b == '??' else re.escape(bytes([int(b, 16)])) for b in bs)
        sec = [s for s in self.secs if s[0] == section][0] if section else None
        data = self.d[sec[3]:sec[3] + sec[4]] if sec else self.d
        base = sec[1] if sec else 0
        return [base + m.start() for m in re.finditer(rx, data, re.S)]

    def strings(self, s):
        out = []
        for enc in ('ascii', 'utf-16le'):
            b = s.encode(enc) + (b'\0' if enc == 'ascii' else b'\0\0')
            st = 0
            while True:
                i = self.d.find(b, st)
                if i < 0:
                    break
                r = self.off2rva(i)
                if r is not None:
                    out.append((r, enc))
                st = i + 1
        return out


DUMPBIN = r'C:\Program Files\Microsoft Visual Studio\18\Community\VC\Tools\MSVC\14.50.35717\bin\Hostx64\x64\dumpbin.exe'


def dis(pe, s, e):
    a, b = pe.base + s, pe.base + e
    r = subprocess.run([DUMPBIN, '/NOLOGO', '/disasm:nobytes', '/range:0x%X,0x%X' % (a, b), pe.path], capture_output=True, text=True)
    for line in r.stdout.splitlines():
        if line.startswith('  0000'):
            print(line[2:].replace('0000000140', '  ', 1)[:150])


def num(x):
    return int(x, 16) if x.lower().startswith('0x') else int(x, 16 if re.fullmatch(r'[0-9a-fA-F]+', x) and any(c in 'abcdefABCDEF' for c in x) else 10)


def main():
    exe = game_exe()
    pe = PE(exe)
    cmd = sys.argv[1]
    if cmd == 'str':
        for s in sys.argv[2:]:
            for r, enc in pe.strings(s):
                print('%r %s at rva 0x%X (%s)' % (s, enc, r, pe.sec_of(r)))
                for x, k in pe.rip_xrefs(r):
                    f = pe.func(x)
                    print('   ref at 0x%X in function 0x%X..0x%X' % (x, f[0], f[1]) if f else '   ref at 0x%X' % x)
    elif cmd == 'callers':
        for a in sys.argv[2:]:
            t = pe.rva(num(a))
            for c in pe.callers(t):
                f = pe.func(c)
                print('call at 0x%X in function 0x%X..0x%X' % (c, f[0], f[1]) if f else 'call at 0x%X' % c)
    elif cmd == 'refs':
        for a in sys.argv[2:]:
            t = pe.rva(num(a))
            for x, k in pe.rip_xrefs(t):
                f = pe.func(x)
                print('ref at 0x%X in function 0x%X..0x%X' % (x, f[0], f[1]) if f else 'ref at 0x%X' % x)
    elif cmd == 'pat':
        sec = '.text'
        if '--sec' in sys.argv:
            i = sys.argv.index('--sec'); sec = sys.argv[i + 1] or None; del sys.argv[i:i + 2]
        for h in pe.pattern(' '.join(sys.argv[2:]), sec):
            f = pe.func(h)
            print('0x%X%s' % (h, ' in function 0x%X..0x%X' % f if f else ''))
    elif cmd == 'func':
        f = pe.func(pe.rva(num(sys.argv[2])))
        print('0x%X..0x%X' % f if f else 'none')
    elif cmd == 'dis':
        s = pe.rva(num(sys.argv[2]))
        if len(sys.argv) > 3:
            e = pe.rva(num(sys.argv[3]))
        else:
            f = pe.func(s)
            s, e = f
        dis(pe, s, e)
    elif cmd == 'data':
        s = pe.rva(num(sys.argv[2])); n = int(sys.argv[3]) if len(sys.argv) > 3 else 64
        o = pe.off(s)
        b = pe.d[o:o + n]
        print(b.hex(' '))
        for i in range(0, len(b) - 7, 8):
            print('  +%02X %016X' % (i, struct.unpack_from('<Q', b, i)[0]))
    elif cmd == 'version':
        cnt = {}
        for m in re.finditer(rb'(?<![0-9a-f])[0-9a-f]{12}(?![0-9a-f])', pe.d):
            cnt[m.group()] = cnt.get(m.group(), 0) + 1
        print(sorted(cnt.items(), key=lambda x: -x[1])[:3])


if __name__ == '__main__':
    main()
