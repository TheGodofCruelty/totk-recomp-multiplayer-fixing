"""Typed BYML (v2-v7, little-endian) reader + writer, for editing game data and writing it back.

Values keep their BYML type through a round trip:
  str (A0)  bytes (A1)  list (C0)  dict (C1)  bool (D0)  int = int32 (D1)  float = float32 (D2)
  U32 (D3)  I64 (D4)  U64 (D5)  F64 (D6)  None (FF)
New values: plain int -> int32, plain float -> float32; wrap in U32/I64/U64/F64 for the others.
"""
import struct


class U32(int):
    pass


class I64(int):
    pass


class U64(int):
    pass


class F64(float):
    pass


def read(data):
    assert data[:2] in (b'YB', b'BY'), 'not BYML'
    E = '<' if data[:2] == b'YB' else '>'
    version = struct.unpack_from(E + 'H', data, 2)[0]
    keys_off, strs_off, root_off = struct.unpack_from(E + 'III', data, 4)

    def u32(o):
        return struct.unpack_from(E + 'I', data, o)[0]

    def count(o):
        return u32(o) >> 8 if E == '<' else u32(o) & 0xFFFFFF

    def strtab(o):
        if not o:
            return []
        assert data[o] == 0xC2
        n = count(o)
        offs = [u32(o + 4 + i * 4) for i in range(n)]
        return [data[o + s:data.index(b'\0', o + s)].decode('utf-8') for s in offs]

    keys, strs = strtab(keys_off), strtab(strs_off)

    def val(t, raw):
        if t == 0xA0:
            return strs[raw]
        if t == 0xA1:
            return bytes(data[raw + 4:raw + 4 + u32(raw)])
        if t in (0xC0, 0xC1):
            return node(raw)
        if t == 0xD0:
            return bool(raw)
        if t == 0xD1:
            return struct.unpack(E + 'i', struct.pack(E + 'I', raw))[0]
        if t == 0xD2:
            return struct.unpack(E + 'f', struct.pack(E + 'I', raw))[0]
        if t == 0xD3:
            return U32(raw)
        if t == 0xD4:
            return I64(struct.unpack_from(E + 'q', data, raw)[0])
        if t == 0xD5:
            return U64(struct.unpack_from(E + 'Q', data, raw)[0])
        if t == 0xD6:
            return F64(struct.unpack_from(E + 'd', data, raw)[0])
        if t == 0xFF:
            return None
        raise ValueError(f'unsupported BYML type {t:#x}')

    def node(o):
        t, n = data[o], count(o)
        if t == 0xC0:
            types = data[o + 4:o + 4 + n]
            vo = o + 4 + ((n + 3) & ~3)
            return [val(types[i], u32(vo + i * 4)) for i in range(n)]
        if t == 0xC1:
            out = {}
            for i in range(n):
                w = u32(o + 4 + i * 8)
                ki, kt = (w & 0xFFFFFF, w >> 24) if E == '<' else (w >> 8, w & 0xFF)
                out[keys[ki]] = val(kt, u32(o + 8 + i * 8))
            return out
        raise ValueError(f'unsupported BYML node {t:#x} at {o:#x}')

    root = node(root_off) if root_off else None
    doc = Doc(root, version) if isinstance(root, dict) else DocList(root, version)
    doc.endian = E
    return doc


class Doc(dict):
    """Root dict that remembers the BYML version it was read from."""
    def __init__(self, root, version, endian='<'):
        super().__init__(root)
        self.version = version
        self.endian = endian


class DocList(list):
    def __init__(self, root, version, endian='<'):
        super().__init__(root or [])
        self.version = version
        self.endian = endian


def _hdr(E, t, n):
    return struct.pack(E + 'I', t | n << 8 if E == '<' else t << 24 | n)


def _strtab(strings, E='<'):
    strings = sorted(strings, key=lambda s: s.encode())
    n = len(strings)
    out = bytearray(_hdr(E, 0xC2, n))
    pos = 4 + (n + 1) * 4
    offs, blob = [], bytearray()
    for s in strings:
        offs.append(pos + len(blob))
        blob += s.encode() + b'\0'
    offs.append(pos + len(blob))
    out += struct.pack(f'{E}{n + 1}I', *offs) + blob
    while len(out) % 4:
        out.append(0)
    return out, {s: i for i, s in enumerate(strings)}


def write(root, version=None, endian=None, share=None):
    """share: write identical containers / 64-bit values once (default: for big-endian files, which Nintendo's
    writer shares; the little-endian ones checked here don't)."""
    if version is None:
        version = getattr(root, 'version', 7)
    E = endian or getattr(root, 'endian', '<')
    if share is None:
        share = E == '>'
    keys, strs = set(), set()

    def collect(v):
        if isinstance(v, dict):
            for k, x in v.items():
                keys.add(k)
                collect(x)
        elif isinstance(v, list):
            for x in v:
                collect(x)
        elif isinstance(v, str):
            strs.add(v)
    collect(root)

    buf = bytearray(16)
    keys_off = strs_off = 0
    if keys:
        keys_off = len(buf)
        tab, kidx = _strtab(keys, E)
        buf += tab
    else:
        kidx = {}
    if strs:
        strs_off = len(buf)
        tab, sidx = _strtab(strs, E)
        buf += tab
    else:
        sidx = {}

    shared = {}      # content key -> offset: identical containers / 64-bit values are written once, as Nintendo's does

    def ckey(v):
        if isinstance(v, dict):
            return ('d',) + tuple((k, ckey(x)) for k, x in sorted(v.items(), key=lambda kv: kv[0].encode()))
        if isinstance(v, list):
            return ('l',) + tuple(ckey(x) for x in v)
        return (type(v).__name__, v)

    def typed(v):
        """(type, u32 value) of a value; containers and 64-bit values are written out of line first."""
        if isinstance(v, str):
            return 0xA0, sidx[v]
        if isinstance(v, (bytes, bytearray)):
            o = len(buf)
            buf.extend(struct.pack(E + 'I', len(v)) + v)
            while len(buf) % 4:
                buf.append(0)
            return 0xA1, o
        if isinstance(v, list):
            return 0xC0, container(v)
        if isinstance(v, dict):
            return 0xC1, container(v)
        if isinstance(v, bool):
            return 0xD0, int(v)
        if isinstance(v, U32):
            return 0xD3, int(v) & 0xFFFFFFFF
        if isinstance(v, (I64, U64, F64)):
            k = ckey(v) if share else object()
            if k in shared:
                return {I64: 0xD4, U64: 0xD5, F64: 0xD6}[type(v)], shared[k]
            o = shared[k] = len(buf)
            fmt, t = {I64: ('q', 0xD4), U64: ('Q', 0xD5), F64: ('d', 0xD6)}[type(v)]
            buf.extend(struct.pack(E + fmt, v))
            return t, o
        if isinstance(v, int):
            assert -2**31 <= v < 2**31, f'{v} does not fit int32; wrap it in I64'
            return 0xD1, v & 0xFFFFFFFF
        if isinstance(v, float):
            return 0xD2, struct.unpack(E + 'I', struct.pack(E + 'f', v))[0]
        if v is None:
            return 0xFF, 0
        raise TypeError(type(v))

    def container(v):
        k = ckey(v) if share else object()
        if k in shared:
            return shared[k]
        o = shared[k] = len(buf)
        n = len(v)
        if isinstance(v, list):
            size = 4 + ((n + 3) & ~3) + 4 * n
            buf.extend(bytes(size))
            items = [typed(x) for x in v]
            buf[o:o + 4] = _hdr(E, 0xC0, n)
            for i, (t, raw) in enumerate(items):
                buf[o + 4 + i] = t
                struct.pack_into(E + 'I', buf, o + 4 + ((n + 3) & ~3) + 4 * i, raw)
        else:
            buf.extend(bytes(4 + 8 * n))
            buf[o:o + 4] = _hdr(E, 0xC1, n)
            for i, k in enumerate(sorted(v, key=lambda k: k.encode())):
                t, raw = typed(v[k])
                struct.pack_into(E + 'II', buf, o + 4 + 8 * i, kidx[k] | t << 24 if E == '<' else kidx[k] << 8 | t, raw)
        return o

    root_off = container(root) if root is not None else 0
    struct.pack_into(E + '2sHIII', buf, 0, b'YB' if E == '<' else b'BY', version, keys_off, strs_off, root_off)
    return bytes(buf)


def same(a, b):
    """Deep equality that also compares BYML types (int vs U32, float vs F64, ...)."""
    if type(a) in (Doc, DocList) or type(b) in (Doc, DocList):
        pass
    elif type(a) is not type(b):
        return False
    if isinstance(a, dict):
        return a.keys() == b.keys() and all(same(a[k], b[k]) for k in a)
    if isinstance(a, list):
        return len(a) == len(b) and all(same(x, y) for x, y in zip(a, b))
    return a == b
