#!/usr/bin/env python3
"""Checks a built RtlWifiNative against the macOS it runs on, without loading it.

1. Every symbol the kext imports is exported by the kernel or a kext it lists as a library.
2. Every vtable slot of its classes holds what Apple's superclass has there, or an override of the same function."""
import os, struct, subprocess, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from kc import Collection, demangle

PARENT = {'RtlWifiNative': 'IO80211Controller', 'RtlWifiNativeInterface': 'IO80211InfraProtocol'}


class Kext:
    def __init__(self, path):
        self.b = b = open(path, 'rb').read()
        assert struct.unpack_from('<I', b)[0] == 0xfeedfacf, 'not a 64-bit Mach-O'
        self.segs, self.syms, self.reloc = [], [], {}
        p, dysym = 32, None
        for _ in range(struct.unpack_from('<I', b, 16)[0]):
            c, s = struct.unpack_from('<II', b, p)
            if c == 0x19:
                self.segs.append(struct.unpack_from('<QQQQ', b, p + 24))
            elif c == 2:
                so, n, st, _ = struct.unpack_from('<IIII', b, p + 8)
                for i in range(n):
                    x, t, _, _, v = struct.unpack_from('<IBBHQ', b, so + 16 * i)
                    self.syms.append((b[st + x:b.index(b'\0', st + x)].decode(), t, v))
            elif c == 0xb:
                dysym = struct.unpack_from('<18I', b, p + 8)
            p += s
        base = self.segs[0][0]
        for i in range(dysym[15]):
            a, info = struct.unpack_from('<iI', b, dysym[14] + 8 * i)
            self.reloc[base + a] = self.syms[info & 0xffffff][0]
        self.addr = {v: n for n, t, v in self.syms if t & 0xe and not t & 0xe0}
        self.name = {n: v for n, t, v in self.syms if t & 0xe and not t & 0xe0}
        self.undefined = {n for n, t, _ in self.syms if not t & 0xe and not t & 0xe0}

    def vtable(self, cls, count):
        a = self.name['__ZTV%d%s' % (len(cls), cls)] + 16
        for i in range(count):
            va = a + 8 * i
            if va in self.reloc:
                yield self.reloc[va]
                continue
            fo = next(fo + va - sa for sa, _, fo, fs in self.segs if sa <= va < sa + fs)
            yield self.addr.get(struct.unpack_from('<Q', self.b, fo)[0])


def signature(name):
    return name.split('::', 1)[1].replace('~', '~#').split('#')[0] if '::~' in name else name.split('::', 1)[-1]


def main():
    kc, k, bad = Collection(), Kext(sys.argv[1]), 0
    missing = sorted(n for n in k.undefined if n not in kc.external)
    for n in missing:
        print('MISSING SYMBOL', demangle([n])[0])
    bad += len(missing)
    for cls, parent in PARENT.items():
        apple = kc.vtable(parent)
        ours = list(k.vtable(cls, len(apple)))
        inherited = overridden = 0
        for i, (a, o) in enumerate(zip(apple, ours)):
            if a == o and 'pure_virtual' not in a:
                inherited += 1
                continue
            da, do = demangle([a, o or 'nothing'])
            own = do.split('::')[0] == cls
            # a pure slot has no name of its own: use Apple's driver for it
            if 'pure_virtual' in a:
                da = demangle([kc.vtable({'RtlWifiNative': 'AppleBCMWLANCore'}.get(cls, 'AppleBCMWLANSkywalkInterface'))[i]])[0]
            if own and signature(da) == signature(do):
                overridden += 1
            else:
                bad += 1
                print('SLOT %d of %s: Apple has %s, we have %s' % (i, cls, da, do))
        size = kc.size(parent)
        print('%s: %d slots, %d inherited from %s, %d overridden (superclass size %d)'
              % (cls, len(apple), inherited, parent, overridden, size))
    print('%d imported symbols, %d missing' % (len(k.undefined), len(missing)))
    if bad:
        sys.exit('NOT COMPATIBLE with this macOS: %d problems' % bad)
    print('compatible with this macOS')


main()
