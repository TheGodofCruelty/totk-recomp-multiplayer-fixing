"""Nintendo BYML (version 7) reader, taken from the arnaldolima1 fork's tools/achievements.py (MIT). Used by
tools/link_figure.py (armor and weapon parameters)."""
import struct


def read_byml(data):
    """A BYML document (version 7, either byte order) as Python values; 0x20 hash maps as dicts."""
    e = '<' if data[:2] == b'YB' else '>'
    bo = 'little' if e == '<' else 'big'
    assert data[:2] in (b'YB', b'BY'), 'not a BYML'
    keys_at, strings_at, root = struct.unpack_from(e + 'III', data, 4)

    def strtab(off):
        n = int.from_bytes(data[off + 1:off + 4], bo)
        offs = struct.unpack_from(f'{e}{n + 1}I', data, off + 4)
        return [data[off + offs[i]:data.index(0, off + offs[i])].decode('utf-8') for i in range(n)]
    keys = strtab(keys_at) if keys_at else []
    strings = strtab(strings_at) if strings_at else []

    def value(t, raw):
        if t == 0xA0: return strings[raw]
        if t == 0xD0: return bool(raw)
        if t == 0xD1: return struct.unpack(e + 'i', struct.pack(e + 'I', raw))[0]
        if t == 0xD2: return struct.unpack(e + 'f', struct.pack(e + 'I', raw))[0]
        if t == 0xD3: return raw
        if t == 0xD4: return struct.unpack_from(e + 'q', data, raw)[0]
        if t == 0xD5: return struct.unpack_from(e + 'Q', data, raw)[0]
        if t == 0xD6: return struct.unpack_from(e + 'd', data, raw)[0]
        if t == 0xFF: return None
        return node(raw)

    def node(off):
        t, n = data[off], int.from_bytes(data[off + 1:off + 4], bo)
        if t == 0xC0:
            types, vals = data[off + 4:off + 4 + n], off + 4 + ((n + 3) & ~3)
            return [value(types[i], struct.unpack_from(e + 'I', data, vals + 4 * i)[0]) for i in range(n)]
        if t == 0xC1:
            out = {}
            for i in range(n):
                p = off + 4 + 8 * i
                out[keys[int.from_bytes(data[p:p + 3], bo)]] = value(data[p + 3], struct.unpack_from(e + 'I', data, p + 4)[0])
            return out
        if t == 0x20:
            types = data[off + 4 + 8 * n:off + 4 + 9 * n]
            return {struct.unpack_from(e + 'I', data, off + 4 + 8 * i)[0]:
                    value(types[i], struct.unpack_from(e + 'I', data, off + 8 + 8 * i)[0]) for i in range(n)}
        if t == 0x21:
            types = data[off + 4 + 12 * n:off + 4 + 13 * n]
            return {struct.unpack_from(e + 'Q', data, off + 4 + 12 * i)[0]:
                    value(types[i], struct.unpack_from(e + 'I', data, off + 12 + 12 * i)[0]) for i in range(n)}
        if t == 0xA1:
            return bytes(data[off + 8:off + 8 + struct.unpack_from(e + 'I', data, off + 4)[0]])
        raise ValueError(f'BYML node type {t:#x}')
    return node(root)
