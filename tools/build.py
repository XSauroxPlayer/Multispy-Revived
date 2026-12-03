"""Builds the playable game folder straight from the original CD image (Multispy.iso), no mounting, no installer.

    python tools/build.py [--iso Multispy.iso] [--out game]

Copies the game files from the disc (the 16-bit launcher and projector, the autorun file and the QuickTime installer
are left out), unpacks the QuickTime 2.1.1 runtime from the installer QTIME\\QTW32.EXE into DATA\\ (nothing is
installed in Windows), then adds our msvfw32.dll (DATA\\) and Multispy.exe (from build.bat), SPY32.INI (sound
settings of the projector) and multispy.ini (our settings). Files already in the folder that are not on the disc
(settings, logs) are kept; disc files are rewritten only when their size differs.
"""
import argparse
import os
import shutil
import struct
import sys
from datetime import datetime

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

# disc files the game does not need (upper-case paths): 16-bit launcher, projector and Xtras, autorun, installer
SKIP = {'AUTORUN.INF', 'MULTISPY.EXE', 'MULTISPY.INI', 'QTIME', 'DATA\\SPY16.EXE'}
SKIP_EXT = {'.X16'}

QT_INSTALLER = 'QTIME\\QTW32.EXE'
# the QuickTime files the projector needs: the API, the component manager and every component (codecs)
QT_KEEP = lambda name: name in ('QTIM32.DLL', 'CMGR32.DLL') or name.endswith('.QTC')

OURS = [  # (source, path in the game folder)
    (os.path.join(ROOT, 'wrapper', 'build', 'msvfw32', 'Release', 'msvfw32.dll'), 'DATA\\msvfw32.dll'),
    (os.path.join(ROOT, 'wrapper', 'build', 'launcher', 'Release', 'Multispy.exe'), 'Multispy.exe'),
    (os.path.join(ROOT, 'wrapper', 'SPY32.INI'), 'DATA\\SPY32.INI'),
]


class Image:
    """An ISO 9660 image with 2048-byte sectors."""

    def __init__(self, path):
        self.f = open(path, 'rb')

    def read(self, lba, length):
        self.f.seek(lba * 2048)
        return self.f.read(length)


def volume_root(img):
    """The root directory record of the Joliet volume (names with their case) or else of the primary one."""
    primary = joliet = None
    for lba in range(16, 64):
        d = img.read(lba, 2048)
        if d[1:6] != b'CD001' or d[0] == 255:
            break
        if d[0] == 1:
            primary = d
        elif d[0] == 2 and d[88:91] in (b'%/@', b'%/C', b'%/E'):
            joliet = d
    vd = joliet or primary
    if not vd:
        sys.exit('no ISO 9660 volume in the image')
    return vd[156:190], joliet is not None


def walk(img, record, joliet, path=''):
    """Yields (relative path, lba, size, date, is_dir) for everything below a directory record."""
    lba, size = struct.unpack_from('<I', record, 2)[0], struct.unpack_from('<I', record, 10)[0]
    data = img.read(lba, size)
    pos = 0
    while pos < len(data):
        n = data[pos]
        if n == 0:  # records do not cross sectors
            pos = (pos // 2048 + 1) * 2048
            continue
        r = data[pos:pos + n]
        pos += n
        raw = r[33:33 + r[32]]
        if raw in (b'\x00', b'\x01'):
            continue
        name = raw.decode('utf-16-be') if joliet else raw.decode('ascii')
        name = name.split(';')[0]
        if not joliet and name.endswith('.'):
            name = name[:-1]
        y, mo, d, h, mi, s = r[18:24]
        date = datetime(1900 + y, mo or 1, d or 1, h, mi, s).timestamp()
        rel = os.path.join(path, name)
        is_dir = bool(r[25] & 2)
        yield rel, struct.unpack_from('<I', r, 2)[0], struct.unpack_from('<I', r, 10)[0], date, is_dir
        if is_dir:
            yield from walk(img, r, joliet, rel)


# ---- QuickTime 2.1.1 from its installer ----

def pe_sections(pe):
    nt = struct.unpack_from('<I', pe, 0x3C)[0]
    if pe[nt:nt + 4] != b'PE\0\0':
        return None, []
    count, opt_size = struct.unpack_from('<H', pe, nt + 6)[0], struct.unpack_from('<H', pe, nt + 20)[0]
    opt = nt + 24
    secs = []
    for i in range(count):
        s = opt + opt_size + 40 * i
        vsize, va, rsize, raw = struct.unpack_from('<IIII', pe, s + 8)
        secs.append((va, max(vsize, rsize), raw))
    return opt, secs


def rva_to_off(secs, rva):
    for va, size, raw in secs:
        if va <= rva < va + size:
            return rva - va + raw
    raise ValueError(f'RVA {rva:#x} outside the sections')


def export_name(pe):
    """The DLL name in a PE's export directory (the installer stores its files without names)."""
    opt, secs = pe_sections(pe)
    if opt is None:
        return None
    rva = struct.unpack_from('<I', pe, opt + 96)[0]
    if not rva:
        return None
    name_rva = struct.unpack_from('<I', pe, rva_to_off(secs, rva) + 12)[0]
    off = rva_to_off(secs, name_rva)
    return pe[off:pe.index(b'\0', off)].decode('ascii').upper()


def resources(pe, type_id):
    """The data of every resource of a numeric type, in id order."""
    opt, secs = pe_sections(pe)
    rva = struct.unpack_from('<I', pe, opt + 96 + 8 * 2)[0]
    base = rva_to_off(secs, rva)

    def entries(off):
        named, ids = struct.unpack_from('<HH', pe, off + 12)
        for i in range(named + ids):
            yield struct.unpack_from('<II', pe, off + 16 + 8 * i)

    out = []
    for tid, toff in entries(base):
        if tid != type_id:
            continue
        for rid, roff in entries(base + (toff & 0x7FFFFFFF)):
            for _, loff in entries(base + (roff & 0x7FFFFFFF)):
                data_rva, size = struct.unpack_from('<II', pe, base + loff)
                off = rva_to_off(secs, data_rva)
                out.append((rid, pe[off:off + size]))
    return [d for _, d in sorted(out)]


def szdd_files(blob):
    """Unpacks a chain of SZDD files (MS COMPRESS.EXE, LZSS with a 4 KB window)."""
    magic = b'SZDD\x88\xf0\x27\x33'
    pos = blob.find(magic)
    while pos >= 0:
        size = struct.unpack_from('<I', blob, pos + 10)[0]
        win, wp, out, p = bytearray(b' ' * 4096), 4096 - 16, bytearray(), pos + 14
        while len(out) < size:
            flags = blob[p]
            p += 1
            for bit in range(8):
                if len(out) >= size:
                    break
                if flags & (1 << bit):
                    c = blob[p]
                    p += 1
                    out.append(c)
                    win[wp] = c
                    wp = (wp + 1) & 4095
                else:
                    lo, hi = blob[p], blob[p + 1]
                    p += 2
                    src = lo | ((hi & 0xF0) << 4)
                    for i in range((hi & 15) + 3):
                        c = win[(src + i) & 4095]
                        out.append(c)
                        win[wp] = c
                        wp = (wp + 1) & 4095
        yield bytes(out)
        pos = blob.find(magic, p)


def unpack_quicktime(installer, data_dir):
    """QTW32.EXE keeps its payload in resources of type 256: concatenated, a chain of SZDD files."""
    blob = b''.join(resources(installer, 256))
    names = []
    for f in szdd_files(blob):
        name = export_name(f) if f[:2] == b'MZ' else None
        if name and QT_KEEP(name):
            with open(os.path.join(data_dir, name), 'wb') as out:
                out.write(f)
            names.append(name)
    if 'QTIM32.DLL' not in names or 'CVID32.QTC' not in names:
        sys.exit(f'{QT_INSTALLER}: QuickTime files not found (got {names})')
    return names


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('--iso', default=os.path.join(ROOT, 'Multispy.iso'), help='the CD image (default Multispy.iso)')
    ap.add_argument('--out', default=os.path.join(ROOT, 'game'), help='the game folder to make (default game)')
    a = ap.parse_args()
    if not os.path.isfile(a.iso):
        sys.exit(f'{a.iso}: not found')
    img = Image(a.iso)
    root, joliet = volume_root(img)
    os.makedirs(a.out, exist_ok=True)
    written = kept = 0
    installer = None
    for rel, lba, size, date, is_dir in walk(img, root, joliet):
        up = rel.upper()
        if up == QT_INSTALLER:
            installer = img.read(lba, size)
        if up.split(os.sep)[0] in SKIP or up in SKIP or os.path.splitext(up)[1] in SKIP_EXT:
            continue
        dst = os.path.join(a.out, rel)
        if is_dir:
            os.makedirs(dst, exist_ok=True)
            continue
        if os.path.isfile(dst) and os.path.getsize(dst) == size:
            kept += 1
            continue
        with open(dst, 'wb') as f:
            left = size
            while left:
                chunk = min(left, 2048 * 512)
                f.write(img.read(lba, chunk))
                lba += chunk // 2048
                left -= chunk
        os.utime(dst, (date, date))
        written += 1
    print(f'{a.out}: {written} files from the disc written, {kept} already there')
    if not installer:
        sys.exit(f'{QT_INSTALLER} not found on the disc')
    print('QuickTime 2.1.1 runtime unpacked into DATA: ' + ', '.join(unpack_quicktime(installer, os.path.join(a.out, 'DATA'))))

    for src, name in OURS:
        if os.path.isfile(src):
            shutil.copy2(src, os.path.join(a.out, name))
        else:
            print(f'warning: {src} is missing: run build.bat first')
    ini = os.path.join(a.out, 'multispy.ini')
    if not os.path.isfile(ini):
        shutil.copy2(os.path.join(ROOT, 'wrapper', 'multispy.ini'), ini)
    print('Start the game with Multispy.exe in that folder.')


if __name__ == '__main__':
    main()
