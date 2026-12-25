#!/usr/bin/env python3
"""Disassembles functions of Apple's kexts: dis.py '<regex on the demangled name>' [max bytes]

Calls, vtable slots (when the class is given as a third argument), strings and pointers are annotated."""
import bisect, os, re, struct, subprocess, sys, tempfile
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from kc import Collection, demangle

MASK = 0xffffffffffffffff


class Disassembler:
    def __init__(self):
        self.k = Collection()
        self.names = dict(zip(self.k.by_name, demangle(list(self.k.by_name))))
        self.addrs = sorted(set(self.k.by_name.values()))
        self.at = {}
        for n, a in self.k.by_name.items():
            self.at.setdefault(a, self.names[n])

    def find(self, pattern):
        for n, s in self.names.items():
            if re.search(pattern, s) and '_os_log_fmt' not in s and 'kalloc_type' not in s and 'MetaClass' not in s:
                yield s, self.k.by_name[n]

    def pointer(self, va):
        try:
            o = self.k.offset(va)
            q = struct.unpack_from('<Q', self.k.m, o)[0]
            v = q if q >> 32 == 0xffffff80 else (q & 0x3fffffff) + self.k.base
            text = self.k.m[o:o + 120].split(b'\0')[0]
        except (TypeError, struct.error):
            return ''
        if len(text) > 2 and all(31 < c < 127 or c == 10 for c in text):
            return repr(text.decode())
        return self.at.get(va) or ('*' + self.at[v] if v in self.at else '')

    def lines(self, a, limit=20000):
        i = bisect.bisect_right(self.addrs, a)
        o = self.k.offset(a)
        code = self.k.m[o:o + min(self.addrs[i] - a, limit)]
        with tempfile.TemporaryDirectory() as t:
            open(t + '/f.s', 'w').write('.text\n_f:\n.byte ' + ','.join(map(str, code)) + '\n')
            subprocess.run(['clang', '-arch', 'x86_64', '-c', t + '/f.s', '-o', t + '/f.o'], check=True)
            out = subprocess.run(['objdump', '-d', '--no-show-raw-insn', '--x86-asm-syntax=intel', t + '/f.o'],
                                 capture_output=True, text=True, check=True).stdout
        for l in out.splitlines():
            m = re.match(r'\s*([0-9a-f]+):\s*(.*)', l)
            if not m:
                continue
            t = re.sub(r'\s+', ' ', re.sub(r'<_f\+0x[0-9a-f]+>', '', m[2])).strip()
            c = re.search(r'^(call|jmp)q? 0x([0-9a-f]+)', t)
            if c and (int(c[2], 16) + a) & MASK in self.at:
                t = c[1] + ' ' + self.at[(int(c[2], 16) + a) & MASK]
            c = re.search(r'## 0x([0-9a-f]+)', t)
            if c:
                t = t.split('##')[0] + '; ' + self.pointer((int(c[1], 16) + a) & MASK)
            yield int(m[1], 16), t


def main():
    d = Disassembler()
    slots = demangle(d.k.vtable(sys.argv[3])) if len(sys.argv) > 3 else []
    for name, a in d.find(sys.argv[1]):
        print('##', name, hex(a))
        for off, t in d.lines(a, int(sys.argv[2]) if len(sys.argv) > 2 else 20000):
            c = re.search(r'(?:call|jmp)q? qword ptr \[\w+ \+ (0x[0-9a-f]+)\]', t)
            if c and int(c[1], 16) // 8 < len(slots):
                t += ' ; ' + slots[int(c[1], 16) // 8] + '?'
            print('%x %s' % (off, t[:200]))


if __name__ == '__main__':
    main()
