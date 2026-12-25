"""Reads symbols and C++ vtables of Apple's kexts from the boot kernel collection of this Mac."""
import mmap, struct, subprocess

KC = '/System/Library/KernelCollections/BootKernelExtensions.kc'
KEXTS = ('com.apple.kernel', 'com.apple.iokit.IONetworkingFamily', 'com.apple.iokit.IOSkywalkFamily',
         'com.apple.iokit.IO80211Family', 'com.apple.driver.corecapture', 'com.apple.driver.AppleBCMWLANCoreMac')


class Collection:
    def __init__(self, path=KC):
        self.f = open(path, 'rb')
        self.m = mmap.mmap(self.f.fileno(), 0, access=mmap.ACCESS_READ)
        self.segs, self.entries = [], {}
        for c, p, s in self._cmds(0):
            if c == 0x19:                                    # LC_SEGMENT_64
                self.segs.append(struct.unpack_from('<QQQQ', self.m, p + 24))
            elif c == 0x80000035:                            # LC_FILESET_ENTRY
                va, fo, so = struct.unpack_from('<QQI', self.m, p + 8)
                self.entries[self.m[p + so:p + s].split(b'\0')[0].decode()] = fo
        self.base = min(s[0] for s in self.segs)             # chained fixups are relative to the lowest segment
        self.by_name, self.by_addr, self.external = {}, {}, set()
        for k in KEXTS:
            for n, t, v in self._symbols(k):
                if t & 0xe0 or not t & 0xe or not v:
                    continue
                self.by_name.setdefault(n, v)
                if t & 1:
                    self.external.add(n)
                if v not in self.by_addr or self.by_addr[v].startswith('l_'):
                    self.by_addr[v] = n

    def _cmds(self, o):
        p = o + 32
        for _ in range(struct.unpack_from('<I', self.m, o + 16)[0]):
            c, s = struct.unpack_from('<II', self.m, p)
            yield c, p, s
            p += s

    def _symbols(self, kext):
        for c, p, s in self._cmds(self.entries[kext]):
            if c == 2:                                       # LC_SYMTAB
                so, n, st, _ = struct.unpack_from('<IIII', self.m, p + 8)
                for i in range(n):
                    x, t, _, _, v = struct.unpack_from('<IBBHQ', self.m, so + 16 * i)
                    yield self.m[st + x:self.m.find(b'\0', st + x)].decode(errors='replace'), t, v

    def offset(self, va):
        for a, _, fo, fs in self.segs:
            if a <= va < a + fs:
                return fo + va - a

    def vtable(self, cls):
        o = self.offset(self.by_name['__ZTV%d%s' % (len(cls), cls)]) + 16
        out = []
        while True:
            q = struct.unpack_from('<Q', self.m, o)[0]
            v = q if q >> 32 == 0xffffff80 else (q & 0x3fffffff) + self.base if q else 0   # the kernel itself is not chained
            n = self.by_addr.get(v)
            if n is None or n.startswith('__ZTV') or not (n.startswith('__Z') or n == '___cxa_pure_virtual'):
                return out
            out.append(n)
            o += 8

    def size(self, cls):
        """Instance size, taken from the MetaClass constructor (mov ecx, imm32)."""
        for c in ('C2', 'C1'):
            n = '__ZN%d%s9MetaClass%sEv' % (len(cls), cls, c)
            if n in self.by_name:
                o = self.offset(self.by_name[n])
                b = self.m[o:o + 90]
                return struct.unpack_from('<I', b, b.index(b'\xb9') + 1)[0]


def demangle(names):
    r = subprocess.run(['c++filt', '-_'], input='\n'.join(names) + '\n', capture_output=True, text=True, check=True)
    return r.stdout.split('\n')[:len(names)]
