#!/usr/bin/env python3
"""dexcheck - does every framework member the app's dex references actually
exist in a given framework.jar?

The SysTest/GLTest apps are compiled against hand-written stubs (no aapt, no
android.jar), so a stub can promise a method that the real image does not
have.  That failure only shows up as a NoSuchMethodError at runtime, on the
device, in a log you have to pull the card to read - the first SysTest boot on
the CM6 rig died exactly that way (android.graphics.Paint.setTypeface).

This reads both dex files (pure Python, no dexdump) and prints, per class, the
member references that resolve to a different prototype (or nothing) in the
image's dex.  Usage:

    dexcheck.py app.apk path/to/framework.jar [-v]

Only members of classes *defined in the framework dex* are checked; anything
else is a library-provided class (java.*) and left alone.
"""
import struct
import sys
import zipfile


class Dex:
    def __init__(self, data):
        self.d = data
        self.strings = []
        (n, off) = self._u4(0x38), self._u4(0x3c)
        for i in range(n):
            self.strings.append(self._string(self._u4(off + 4 * i)))
        (n, off) = self._u4(0x40), self._u4(0x44)
        self.types = [self.string(self._u4(off + 4 * i)) for i in range(n)]
        # proto: (return_type, [params])
        (n, off) = self._u4(0x48), self._u4(0x4c)
        self.protos = []
        for i in range(n):
            shorty, ret, params_off = struct.unpack_from('<III', self.d, off + 12 * i)
            self.protos.append((self.types[ret], tuple(self._typelist(params_off))))
        (n, off) = self._u4(0x58), self._u4(0x5c)
        self.methods = []          # (class, name, (ret, params))
        for i in range(n):
            cls, proto, name = struct.unpack_from('<HHI', self.d, off + 8 * i)
            self.methods.append((self.types[cls], self.string(name), self.protos[proto]))
        (n, off) = self._u4(0x50), self._u4(0x54)
        self.fields = []           # (class, name, type)
        for i in range(n):
            cls, typ, name = struct.unpack_from('<HHI', self.d, off + 8 * i)
            self.fields.append((self.types[cls], self.string(name), self.types[typ]))
        self.classes = {}
        (n, off) = self._u4(0x60), self._u4(0x64)
        for i in range(n):
            class_data = self._u4(off + 32 * i + 24)
            idx = self._u4(off + 32 * i)
            self.classes[self.types[idx]] = self._class_data(class_data)

    # -- primitives -------------------------------------------------------
    def _u4(self, off):
        return struct.unpack_from('<I', self.d, off)[0]

    def _string(self, off):
        p = off
        while self.d[p] & 0x80:
            p += 1
        p += 1
        end = self.d.index(b'\x00', p)
        return self.d[p:end].decode('utf-8', 'replace')

    def string(self, i):
        return self.strings[i]

    def _typelist(self, off):
        if off == 0:
            return []
        (size,) = struct.unpack_from('<I', self.d, off)
        out = []
        for i in range(size):
            (t,) = struct.unpack_from('<H', self.d, off + 4 + 2 * i)
            out.append(self.types[t])
        return out

    def _uleb(self, p):
        res = 0
        shift = 0
        while True:
            b = self.d[p]
            p += 1
            res |= (b & 0x7f) << shift
            shift += 7
            if not b & 0x80:
                return res, p

    def _class_data(self, off):
        """{'methods': {(name, proto): flags}, 'fields': {(name, type): flags}}"""
        mm = {}
        ff = {}
        if off == 0 or off == 0xffffffff:
            return {'methods': mm, 'fields': ff}
        p = off
        sf, p = self._uleb(p)
        inf, p = self._uleb(p)
        dm, p = self._uleb(p)
        vm, p = self._uleb(p)
        # static_fields and instance_fields are *separate* lists: each one's
        # first element carries an absolute field_ids index, the rest are
        # diffs within that list.
        for count in (sf, inf):
            idx = 0
            for _ in range(count):
                diff, p = self._uleb(p)
                acc, p = self._uleb(p)
                idx += diff
                cls, name, typ = self.fields[idx]
                ff[(name, typ)] = acc
        for count in (dm, vm):
            idx = 0
            for _ in range(count):
                diff, p = self._uleb(p)
                acc, p = self._uleb(p)
                code, p = self._uleb(p)
                idx += diff
                cls, name, proto = self.methods[idx]
                mm[(name, proto)] = acc
        return {'methods': mm, 'fields': ff}


def load_dex_from_apk(path):
    return Dex(zipfile.ZipFile(path).read('classes.dex'))


def load_dex_from_jar(path):
    z = zipfile.ZipFile(path)
    name = 'classes.dex'
    if name not in z.namelist():
        raise SystemExit('%s has no classes.dex (not a dex-packaged framework?)' % path)
    return Dex(z.read(name))


def sig(proto):
    ret, params = proto
    return '(%s)%s' % (''.join(params), ret)


def main():
    if len(sys.argv) < 3:
        raise SystemExit(__doc__)
    app = load_dex_from_apk(sys.argv[1])
    fw = load_dex_from_jar(sys.argv[2])
    verbose = '-v' in sys.argv

    missing = {}
    checked = 0
    for cls, name, proto in app.methods:
        if cls not in fw.classes:
            continue                     # java.*/javax.* or the app itself
        checked += 1
        if (name, proto) not in fw.classes[cls]['methods']:
            missing.setdefault(cls, []).append('%s%s' % (name, sig(proto)))
    for cls, name, typ in app.fields:
        if cls not in fw.classes:
            continue
        checked += 1
        f = fw.classes[cls]['fields']
        if (name, typ) not in f:
            missing.setdefault(cls, []).append('%s:%s' % (name, typ))

    # classes the app touches that the image does not define at all: these are
    # provided by another jar on the boot classpath (or are missing entirely,
    # in which case the code path dies with NoClassDefFoundError).
    fw_own = set(app.classes)
    refs = set(c for (c, _n, _p) in app.methods) | set(c for (c, _n, _t) in app.fields)
    unknown = sorted(c for c in refs
                     if c not in fw.classes and c not in fw_own
                     and not c.startswith(('Landroid/graphics/drawable/',))
                     and c[1:].split('/')[0] not in ('java', 'javax'))

    print('%s vs %s' % (sys.argv[1], sys.argv[2]))
    print('%d framework member references checked, %d class(es) with misses'
          % (checked, len(missing)))
    for cls in sorted(missing):
        print('\n%s  (%d defined members in the image)'
              % (cls, len(fw.classes[cls]['methods'])))
        have = sorted(fw.classes[cls]['methods'])
        havef = sorted(fw.classes[cls]['fields'])
        for m in sorted(set(missing[cls])):
            base = m.split('(')[0].split(':')[0]
            similar = [h[0] + sig(h[1]) for h in have if h[0].startswith(base[:6])]
            print('  MISSING %s' % m)
            if similar:
                print('          image has: %s' % ', '.join(similar[:6]))
            if ':' in m:
                same = [n for (n, _t) in havef if n[:6] == m.split(':')[0][:6]]
                if same:
                    print('          image fields: %s' % ', '.join(same[:8]))
        if verbose:
            print('  all: %s' % ', '.join(h[0] + sig(h[1]) for h in have))
    if unknown:
        print('\nclasses not defined in the image (%d) - other boot jars or absent:'
              % len(unknown))
        for c in unknown:
            print('  %s' % c)
    return 0 if not missing else 1


if __name__ == '__main__':
    sys.exit(main())
