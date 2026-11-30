"""Byte patterns for every game address the framework uses, so one ROTTRFramework.asi finds them in any build of
ROTTR.exe with the same game code (Steam, GOG, ...). Writes src/game_patterns.inc, read by src/game_build.cpp.

The reference is the Steam ROTTR.exe the framework's addresses come from; its dumpbin listing (retail.txt) gives the
instruction boundaries and each operand's target. For each address:
- code: the instructions from the one holding it on (then earlier ones too), every operand that moves with the layout a
  wildcard (rel32 calls / jumps, RIP-relative displacements, image-relative displacements, DIR64 relocations), longer
  until it matches exactly once in the reference and in every other build given;
- otherwise (data, or code whose own bytes are not unique everywhere): an instruction that refers to it (or, for data,
  to a place at most 0x200 bytes before it): the address is that instruction's target plus the difference.
Each code address also gets a mask of the bytes in [address, address + 256) that move with the layout:
GameBuild::VerifyBytes skips them on other builds.

Usage: python -I make_patterns.py <steam ROTTR.exe> <steam listing> <src dir> <out .inc> [<other ROTTR.exe> ...]
The listing: dumpbin -nologo -disasm:nobytes ROTTR.exe > retail.txt
"""
import bisect
import json
import os
import re
import struct
import sys

IMAGE_BASE = 0x140000000
VERIFY_WINDOW = 256


class Image:
    def __init__(self, path):
        self.path = path
        self.data = open(path, 'rb').read()
        d = self.data
        e = struct.unpack_from('<I', d, 0x3C)[0]
        self.timestamp = struct.unpack_from('<I', d, e + 8)[0]
        nsec = struct.unpack_from('<H', d, e + 6)[0]
        optsz = struct.unpack_from('<H', d, e + 20)[0]
        opt = e + 24
        self.image_size = struct.unpack_from('<I', d, opt + 56)[0]
        self.sections = {}
        so = opt + optsz
        for i in range(nsec):
            name = d[so + i * 40:so + i * 40 + 8].rstrip(b'\0').decode(errors='replace')
            vsz, va, rsz, raw = struct.unpack_from('<IIII', d, so + i * 40 + 8)
            self.sections[name] = (va, vsz, raw, rsz)
        va, vsz, raw, rsz = self.sections['.text']
        self.text_rva = va
        self.text = d[raw:raw + min(vsz, rsz)]
        reloc_rva, reloc_size = struct.unpack_from('<II', d, opt + 112 + 5 * 8)
        self.dir64 = set()
        off = self.rva_to_off(reloc_rva)
        end = off + reloc_size
        while off is not None and off < end:
            page, size = struct.unpack_from('<II', d, off)
            if size < 8:
                break
            for k in range((size - 8) // 2):
                entry = struct.unpack_from('<H', d, off + 8 + k * 2)[0]
                if entry >> 12 == 10:
                    self.dir64.add(page + (entry & 0xFFF))
            off += size

    def rva_to_off(self, rva):
        for va, vsz, raw, rsz in self.sections.values():
            if va <= rva < va + max(vsz, rsz):
                return raw + rva - va
        return None

    def section_of(self, rva):
        for name, (va, vsz, raw, rsz) in self.sections.items():
            if va <= rva < va + vsz:
                return name
        return None

    def bytes_at(self, rva, n):
        off = self.rva_to_off(rva)
        return self.data[off:off + n] if off is not None else b''

    def u32(self, rva):
        b = self.bytes_at(rva, 4)
        return struct.unpack('<I', b)[0] if len(b) == 4 else None

    def u64(self, rva):
        b = self.bytes_at(rva, 8)
        return struct.unpack('<Q', b)[0] if len(b) == 8 else None

    # (v1.1.0) RTTI (x64 MSVC): a vtable's [-1] is its complete object locator (signature 1, the object's offset, the
    # type descriptor's RVA, ..., its own RVA); the type descriptor holds the class's mangled name, the same in every build
    def class_of_vtable(self, rva):
        p = self.u64(rva - 8)
        if p is None or p < IMAGE_BASE:
            return None
        col = p - IMAGE_BASE
        if self.u32(col) != 1 or self.u32(col + 20) != col:
            return None
        td = self.u32(col + 12)
        off = self.rva_to_off(td + 16) if td else None
        if off is None:
            return None
        end = self.data.find(b'\0', off)
        return self.u32(col + 4), self.data[off:end]

    def vtables_of(self, cls):
        """The vtables whose locator names this class (and object offset)."""
        objoff, name = cls
        out = []
        rdata = self.sections.get('.rdata')
        if not rdata:
            return out
        rva0, vsz, raw, rsz = rdata
        blob = self.data[raw:raw + min(vsz, rsz)]
        k = self.data.find(b'\0' + name + b'\0')
        while k >= 0:
            td = None
            for va, s_vsz, s_raw, s_rsz in self.sections.values():
                if s_raw <= k + 1 - 16 < s_raw + s_rsz:
                    td = va + k + 1 - 16 - s_raw
            if td is not None:
                want = struct.pack('<I', td)
                p = blob.find(want)
                while p >= 0:
                    col = rva0 + p - 12
                    if p >= 12 and self.u32(col) == 1 and self.u32(col + 20) == col and self.u32(col + 4) == objoff:
                        ptr = struct.pack('<Q', IMAGE_BASE + col)
                        q = blob.find(ptr)
                        while q >= 0:
                            if q % 8 == 0:
                                out.append(rva0 + q + 8)
                            q = blob.find(ptr, q + 1)
                    p = blob.find(want, p + 1)
            k = self.data.find(b'\0' + name + b'\0', k + 1)
        return sorted(set(out))


LINE = re.compile(r'^\s+0000000([0-9A-F]{9}): (\S+)\s*(.*)$')
TARGET = re.compile(r'\b0*(14[0-9A-F]{7})h?\b')
IMGREL = re.compile(r'\+0*([0-9A-F]{4,8})h\]')


def read_listing(path, image):
    starts, targets, imgrel = [], {}, {}
    with open(path, 'r', encoding='latin-1') as f:
        for line in f:
            m = LINE.match(line)
            if not m:
                continue
            rva = int(m.group(1), 16) - IMAGE_BASE
            starts.append(rva)
            ops = m.group(3)
            t = TARGET.search(ops)
            if t:
                targets[rva] = int(t.group(1), 16) - IMAGE_BASE
            elif '[' in ops and '+' in ops:
                r = IMGREL.search(ops)
                if r:
                    v = int(r.group(1), 16)
                    if 0x1000 <= v < image.image_size and image.section_of(v) not in (None, '.text'):
                        imgrel[rva] = v
    starts.sort()
    return starts, targets, imgrel


class Reference:
    def __init__(self, image, starts, targets, imgrel):
        self.image = image
        self.starts = starts
        self.targets = targets
        self.imgrel = imgrel
        self.refs_by_target = {}
        for at, t in targets.items():
            self.refs_by_target.setdefault(t, []).append(at)
        self.target_keys = sorted(self.refs_by_target)

    def insn(self, rva):
        i = bisect.bisect_right(self.starts, rva) - 1
        if i < 0 or i + 1 >= len(self.starts):
            return None
        return self.starts[i], self.starts[i + 1]

    def wildcards(self, start, end):
        """Offsets (from start) in [start, end) that move with the layout."""
        out = set()
        i = bisect.bisect_right(self.starts, start) - 1
        i = max(i, 0)
        while i + 1 < len(self.starts) and self.starts[i] < end:
            s, e = self.starts[i], self.starts[i + 1]
            ib = self.image.bytes_at(s, e - s)
            enc = None
            t = self.targets.get(s)
            if t is not None and e - s >= 5:
                enc = struct.pack('<I', (t - e) & 0xFFFFFFFF)
            elif s in self.imgrel:
                enc = struct.pack('<I', self.imgrel[s])
            if enc is not None:
                pos = ib.rfind(enc)
                if pos >= 0:
                    for k in range(4):
                        o = s + pos + k - start
                        if 0 <= o < end - start:
                            out.add(o)
            i += 1
        for r in range(start - 7, end):
            if r in self.image.dir64:
                for k in range(8):
                    o = r + k - start
                    if 0 <= o < end - start:
                        out.add(o)
        return out


def to_regex(data, wild):
    return re.compile(b''.join(b'.' if i in wild else re.escape(bytes([b])) for i, b in enumerate(data)), re.S)


def matches(image, rx, limit=3):
    """Where the pattern matches, overlapping matches too (the runtime scan counts those)."""
    found = []
    m = rx.search(image.text)
    while m:
        found.append(image.text_rva + m.start())
        if len(found) >= limit:
            break
        m = rx.search(image.text, m.start() + 1)
    return found


def has_anchor(length, wild):
    """Four fixed bytes in a row: what the runtime scan looks for first."""
    run = 0
    for i in range(length):
        run = 0 if i in wild else run + 1
        if run >= 4:
            return True
    return False


def unique_everywhere(ref, others, data, wild, start):
    if not has_anchor(len(data), wild):
        return False, None
    rx = to_regex(data, wild)
    hits = matches(ref.image, rx)
    if len(hits) != 1 or hits[0] != start:
        return False, None
    found = {}
    for name, img in others.items():
        h = matches(img, rx)
        if len(h) != 1:
            return False, None
        found[name] = h[0]
    return True, found


def grow(ref, others, at, min_len=16, max_len=192, need_others=True):
    """A pattern holding `at` (start, bytes, wildcards, {build: match}), unique in the reference (and every other
    build, when need_others), or None."""
    ins = ref.insn(at)
    if not ins:
        return None
    start, end = ins
    i = bisect.bisect_left(ref.starts, end)
    best_ref_only = None
    while True:
        while end - start < min_len and i + 1 < len(ref.starts):
            end = ref.starts[i + 1]; i += 1
        data = ref.image.bytes_at(start, end - start)
        wild = ref.wildcards(start, end)
        ok, found = unique_everywhere(ref, others if need_others else {}, data, wild, start)
        if ok:
            return start, data, wild, found
        if end - start >= max_len or i + 1 >= len(ref.starts):
            break
        end = ref.starts[i + 1]; i += 1
        min_len = 0
    j = bisect.bisect_left(ref.starts, start)
    for _ in range(32):
        if j == 0:
            break
        j -= 1
        start = ref.starts[j]
        if end - start > 2 * max_len:
            break
        data = ref.image.bytes_at(start, end - start)
        wild = ref.wildcards(start, end)
        ok, found = unique_everywhere(ref, others if need_others else {}, data, wild, start)
        if ok:
            return start, data, wild, found
    return None


def pattern_text(data, wild):
    return ' '.join('??' if i in wild else '%02X' % b for i, b in enumerate(data))


def verify_mask(ref, rva):
    """VERIFY_WINDOW / 64 words: bit k of word w set when byte rva + 64 * w + k moves with the layout."""
    words = [0] * (VERIFY_WINDOW // 64)
    for o in ref.wildcards(rva, rva + VERIFY_WINDOW):
        if 0 <= o < VERIFY_WINDOW:
            words[o // 64] |= 1 << (o % 64)
    return words


def anchor_of(pattern, counts):
    """The offset of the pattern's four fixed bytes in a row that are rarest in the reference's code: the runtime scan
    looks for them first."""
    cells = pattern.split()
    best = None
    for i in range(len(cells) - 3):
        w = cells[i:i + 4]
        if '??' in w:
            continue
        v = int(w[0], 16) | int(w[1], 16) << 8 | int(w[2], 16) << 16 | int(w[3], 16) << 24
        c = counts.get(v, 0)
        if best is None or c < best[0]:
            best = (c, i)
    return best[1] if best else -1


def window_counts(image, values):
    """How often each 32-bit value in `values` is at any byte of the image's code."""
    import array
    from collections import Counter
    counts = Counter()
    t = image.text
    for a in range(4):
        n = (len(t) - a) // 4
        arr = array.array('I', t[a:a + 4 * n])
        counts.update(v for v in arr if v in values)
    return counts


def code_entry(ref, others, rva):
    p = grow(ref, others, rva)
    if p:
        start, data, wild, found = p
        return {'kind': 0, 'pattern': pattern_text(data, wild), 'offset': rva - start, 'disp': 0, 'end': 0, 'delta': 0,
                'found': {k: v + rva - start for k, v in found.items()}}
    return ref_entry(ref, others, rva, code=True)


def ref_entry(ref, others, rva, code=False):
    """Through an instruction referring to rva (or, for data, to up to 0x200 bytes before it)."""
    window = 0 if code else 0x200
    lo = bisect.bisect_left(ref.target_keys, rva - window)
    hi = bisect.bisect_right(ref.target_keys, rva)
    candidates = []
    for k in range(hi - 1, lo - 1, -1):
        t = ref.target_keys[k]
        for at in ref.refs_by_target[t][:16]:
            candidates.append((rva - t, at, t))
        if len(candidates) >= 32:
            break
    tried = 0
    for delta, at, t in candidates:
        ins = ref.insn(at)
        if not ins:
            continue
        s, e = ins
        pos = ref.image.bytes_at(s, e - s).rfind(struct.pack('<I', (t - e) & 0xFFFFFFFF))
        if pos < 0:
            continue
        tried += 1
        p = grow(ref, others, at, min_len=12, max_len=128)
        if p:
            start, data, wild, found = p
            entry = {'kind': 1, 'pattern': pattern_text(data, wild), 'offset': 0, 'disp': s + pos - start,
                     'end': e - start, 'delta': delta, 'found': {}}
            for name, m in found.items():
                img = others[name]
                disp = struct.unpack('<i', img.bytes_at(m + entry['disp'], 4))[0]
                entry['found'][name] = m + entry['end'] + disp + delta
            if all(same_data(ref.image, rva, others[name], g, delta) for name, g in entry['found'].items()):
                return entry
        if tried >= 12:
            break
    return {'kind': -1, 'error': 'no pattern unique in every build'}


def same_data(ref_img, rva, img, at, delta):
    """(v1.1.0) Whether `at` in `img` is the data `rva` is in the reference: a vtable of the same class (RTTI); data
    found through a place before it (delta), the same bytes (relocated pointers aside), the builds' data being laid out
    differently (an AGInstance_ActionGraphInstanceNode vtable found 24 bytes after a float constant was not on GOG)."""
    cls = ref_img.class_of_vtable(rva)
    if cls is not None:
        return img.class_of_vtable(at) == cls
    if delta == 0:
        return True
    if ref_img.section_of(rva) != '.rdata':
        return False
    a, b = ref_img.bytes_at(rva, 16), img.bytes_at(at, 16)
    if len(a) != 16 or len(b) != 16:
        return False
    moved = {k for r in range(rva - 7, rva + 16) if r in ref_img.dir64 for k in range(r - rva, r - rva + 8)}
    return all(a[k] == b[k] for k in range(16) if k not in moved)


ADDR = re.compile(r'\b(kRva[A-Za-z0-9_]*)\s*=\s*(?:static_cast<[^>]+>\()?(?:GameBuild::)?Rva\(\s*0x([0-9A-Fa-f]+)')
CALL = re.compile(r'\bRva\(\s*0x([0-9A-Fa-f]+)')


def inventory(src):
    """(file, name, value): the kRva constants and every other Rva(0x...) in the source."""
    found = []
    for root, _, files in os.walk(src):
        for f in sorted(files):
            if not f.endswith(('.cpp', '.h')) or f == 'game_patterns.inc':
                continue
            text = open(os.path.join(root, f), encoding='utf-8', errors='replace').read()
            named = set()
            for m in ADDR.finditer(text):
                found.append((f, m.group(1), int(m.group(2), 16)))
                named.add(m.start(2))
            for m in CALL.finditer(text):
                if m.start(1) not in named:
                    found.append((f, '', int(m.group(1), 16)))
    return found


def read_manual(path):
    """manual.txt: '<Steam RVA> <build timestamp> <RVA in that build>  [comment]' for the addresses whose code that build
    changed: a pattern grown in that build's code is tried after the Steam one."""
    out = []
    if not os.path.exists(path):
        return out
    for line in open(path, encoding='utf-8'):
        line = line.split('#', 1)[0].split()
        if len(line) >= 3:
            out.append((int(line[0], 16), line[1].upper(), None if line[2] == 'none' else int(line[2], 16)))
    return out


def section_data(image, name):
    va, vsz, raw, rsz = image.sections[name]
    return image.data[raw:raw + min(vsz, rsz)]


def build_entry(ref, others, rva):
    sec = ref.image.section_of(rva)
    if sec and sec != '.text' and others and all(
            sec in o.sections and o.sections[sec][1] == ref.image.sections[sec][1] and
            section_data(o, sec) == section_data(ref.image, sec) for o in others.values()):
        # a section every build has byte for byte (the shaders): the same offset in it
        va, vsz = ref.image.sections[sec][:2]
        return {'kind': 2, 'pattern': '%s %08X' % (sec, vsz), 'offset': 0, 'disp': 0, 'end': 0, 'delta': rva - va,
                'found': {k: o.sections[sec][0] + rva - va for k, o in others.items()},
                'mask': [0] * (VERIFY_WINDOW // 64)}
    if sec == '.text':
        e = code_entry(ref, others, rva)
        e['mask'] = verify_mask(ref, rva)
    elif sec in ('.data', '.rdata', '.pdata', '.tls', '_RDATA'):
        e = ref_entry(ref, others, rva)
        e['mask'] = [0] * (VERIFY_WINDOW // 64)
    else:
        e = {'kind': -1, 'error': 'not in a section (%s)' % sec, 'mask': [0] * (VERIFY_WINDOW // 64)}
    return e


def row(rva, e, names, counts):
    if e['kind'] < 0:
        return '{0x%08Xu, -1, 0, 0, 0, 0, 0, nullptr, {0}, "%s"},   // %s' % (rva, names, e['error'])
    return '{0x%08Xu, %d, %d, %d, %d, %d, %d, "%s", {%s}, "%s"},' % (
        rva, e['kind'], e['offset'], e['disp'], e['end'], e['delta'],
        anchor_of(e['pattern'], counts) if e['kind'] < 2 else -1, e['pattern'],
        ', '.join('0x%Xull' % w for w in e['mask']), names)


def main():
    """Arguments: <steam ROTTR.exe> <steam listing> <src dir> <out .inc> [<other ROTTR.exe>[=<its listing>] ...]
    [fixed:<exe>=<its listing>=<its address table> ...]
    (a listing is needed for a build named in manual.txt)."""
    steam_exe, listing, src, out = sys.argv[1:5]
    ref_img = Image(steam_exe)
    ref = Reference(ref_img, *read_listing(listing, ref_img))
    others, other_listings = {}, {}
    # (v1.1.0) "fixed:<exe>=<listing>=<table>": a build known exactly (EGS's), its every address given by a table
    # ("<steam rva> <its rva or none> ..." lines, each checked beforehand): one kind 5 row per address, first in its
    # group (the runtime takes it as final there: no pattern is tried in that build)
    fixed = []
    for arg in sys.argv[5:]:
        if arg.startswith('fixed:'):
            path, lst, table = arg[len('fixed:'):].split('=')
            img = Image(path)
            entries = {}
            for line in open(table):
                cells = line.split()
                if len(cells) >= 2:
                    entries[int(cells[0], 16)] = None if cells[1] == 'none' else int(cells[1], 16)
            fixed.append(('%08X' % img.timestamp, img, lst, entries))
            continue
        path, _, lst = arg.partition('=')
        img = Image(path)
        key = '%08X' % img.timestamp
        others[key] = img
        if lst:
            other_listings[key] = lst
    consts = inventory(src)
    values = sorted({v for _, _, v in consts})
    print('addresses:', len(consts), 'uses,', len(values), 'distinct', flush=True)
    results = {}
    for n, rva in enumerate(values, 1):
        results[rva] = build_entry(ref, others, rva)
        if n % 100 == 0:
            print(' ', n, 'of', len(values), flush=True)
    # the addresses a build changed: a pattern from that build's own code (its listing), unique in it
    alternatives = {}
    manual = read_manual(os.path.join(os.path.dirname(os.path.abspath(__file__)), 'manual.txt'))
    # (v1.1.0) a vtable no pattern found in a build: that build's vtable of the same class (RTTI), when it has one only
    listed = {(rva, key) for rva, key, _ in manual}
    for rva in values:
        cls = ref_img.class_of_vtable(rva) if ref_img.section_of(rva) == '.rdata' else None
        if cls is None:
            continue
        for key, img in others.items():
            if key in results[rva].get('found', {}) or (rva, key) in listed or key not in other_listings:
                continue
            vt = img.vtables_of(cls)
            if len(vt) == 1:
                print('vtable %X (%s): build %s has it at %X (RTTI)' % (rva, cls[1].decode(errors='replace'), key, vt[0]))
                manual.append((rva, key, vt[0]))
            else:
                print('vtable %X (%s): build %s has %d of that class' % (rva, cls[1].decode(errors='replace'), key, len(vt)))
    other_refs = {}
    for rva, key, at in manual:
        if rva not in results:
            print('manual.txt: %X is not an address the source uses' % rva)
            continue
        if at is None:   # not in that build: its uses there are checked and left off
            e = {'kind': 3, 'pattern': key, 'offset': 0, 'disp': 0, 'end': 0, 'delta': 0, 'found': {},
                 'mask': [0] * (VERIFY_WINDOW // 64), 'absent': key}
            alternatives.setdefault(rva, []).append(e)
            results[rva].setdefault('absent', []).append(key)
            continue
        if key not in other_refs:
            img = others[key]
            other_refs[key] = Reference(img, *read_listing(other_listings[key], img))
        oref = other_refs[key]
        rest = {k: v for k, v in others.items() if k != key}
        e = build_entry(oref, rest, at) if rest else None
        if not e or e['kind'] < 0:
            e = build_entry(oref, {}, at)
        if e['kind'] < 0:
            # code alike byte for byte elsewhere too: that build's offset from an address found near it (in both)
            near = None
            for v in values:
                g = results[v].get('found', {}).get(key)
                if g and abs(g - at) < 0x2000 and abs(v - rva) < 0x2000 and (near is None or abs(g - at) < near[2]):
                    near = (v, g, abs(g - at))
            if not near:
                print('manual.txt: no pattern for %X in build %s at %X' % (rva, key, at))
                continue
            e = {'kind': 4, 'pattern': '%s %08X' % (key, near[0]), 'offset': 0, 'disp': 0, 'end': 0,
                 'delta': at - near[1], 'mask': verify_mask(oref, at)}
        e['found'] = {key: at}
        alternatives.setdefault(rva, []).append(e)
        if results[rva]['kind'] < 0:
            results[rva]['found'] = {}
        results[rva].setdefault('alternatives', []).append({'build': key, 'at': '0x%X' % at})
    values_set = set()
    for e in list(results.values()) + [a for alts in alternatives.values() for a in alts]:
        if 0 <= e['kind'] < 2:
            cells = e['pattern'].split()
            for i in range(len(cells) - 3):
                w = cells[i:i + 4]
                if '??' not in w:
                    values_set.add(int(w[0], 16) | int(w[1], 16) << 8 | int(w[2], 16) << 16 | int(w[3], 16) << 24)
    counts = window_counts(ref_img, values_set)
    names = {}
    for f, name, v in consts:
        names.setdefault(v, []).append('%s:%s' % (f, name) if name else f)

    def found_in(k):
        return sum(1 for rva in values if k in results[rva].get('found', {}) or
                   any(k in a['found'] for a in alternatives.get(rva, [])))

    def absent_in(k):
        return sum(1 for rva in values if k in results[rva].get('absent', []))

    # (v1.1.0) the fixed builds' rows: every address of the source must be in their table
    fixed_rows = {}
    for key, img, lst, entries in fixed:
        missing = [v for v in values if v not in entries]
        if missing:
            sys.exit('fixed table of build %s lacks %d address(es): %s' % (key, len(missing), ' '.join('%X' % v for v in missing[:10])))
        fref = Reference(img, *read_listing(lst, img))
        for v in values:
            at = entries[v]
            mask = verify_mask(fref, at) if at and img.section_of(at) == '.text' else [0] * (VERIFY_WINDOW // 64)
            fixed_rows.setdefault(v, []).append(({'kind': 5, 'pattern': '%s %08X' % (key, at or 0), 'offset': 0, 'disp': 0,
                                                  'end': 0, 'delta': 0, 'mask': mask}, key, at))
        print('fixed build %s: %d of %d addresses, %d not in it' % (key, sum(1 for v in values if entries[v]), len(values),
                                                                    sum(1 for v in values if not entries[v])))
    lines = ['// Generated by tools/patterns/make_patterns.py from the Steam ROTTR.exe (timestamp %08X): do not edit.'
             % ref_img.timestamp,
             '// {Steam RVA, kind (0 code at offset, 1 through a referring instruction, 2 the same offset in a section every',
             '//  build has byte for byte: pattern "<section> <its size>", delta the offset), offset, disp, end, delta,',
             '//  anchor (the offset of 4 fixed bytes the scan looks for first), pattern,',
             '//  verify mask (bit k: byte RVA + k of [RVA, RVA + %d) moves with the layout), names}' % VERIFY_WINDOW,
             '// Rows after the first of one RVA: a build that changed that code (tools/patterns/manual.txt).',
             '// Kind 3: not in that build (pattern: its timestamp): its uses there are checked, the features left off.',
             '// Kind 4: in that build only (pattern: "<its timestamp> <a Steam RVA>"), delta bytes from that address.',
             '// Kind 5: in that build, this address (pattern: "<its timestamp> <its RVA>", 0: not in it), the group\'s',
             '//  first row: that build\'s table (a build known exactly), final there.',
             '// Checked on: ' + (', '.join('%s (%d of %d found, %d not in it)' % (k, found_in(k), len(values), absent_in(k))
                                           for k in others)
                                 or 'no other build') +
             ''.join('; %s (its own table: %d of %d, %d not in it)' % (key, sum(1 for v in values if entries[v]), len(values),
                                                                        sum(1 for v in values if not entries[v]))
                     for key, img, lst, entries in fixed)]
    for rva in values:
        nm = ' '.join(sorted(set(names[rva])))
        for e, key, at in fixed_rows.get(rva, []):
            lines.append(row(rva, e, nm, counts) + ('   // build %s' % key if at else '   // not in build %s' % key))
        lines.append(row(rva, results[rva], nm, counts))
        for a in alternatives.get(rva, []):
            lines.append(row(rva, a, nm, counts) + ('   // build %s' % list(a['found'])[0] if a['kind'] != 3
                                                     else '   // not in build %s' % a['absent']))
    open(out, 'w', newline='\n').write('\n'.join(lines) + '\n')
    print('patterns:', sum(1 for v in values if results[v]['kind'] >= 0), 'of', len(values),
          '(+%d for changed code)' % sum(len(a) for a in alternatives.values()))
    for k in others:
        print('found in build %s: %d of %d, %d not in it' % (k, found_in(k), len(values), absent_in(k)))
    report = os.path.splitext(out)[0] + '.report.json'
    json.dump({('0x%X' % k): dict(v, names=names[k]) for k, v in results.items()}, open(report, 'w'), indent=1)


if __name__ == '__main__':
    main()
