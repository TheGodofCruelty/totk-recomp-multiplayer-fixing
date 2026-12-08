#!/usr/bin/env python3
"""Name the GameData flags of TOTK 1.4.3 from your own game files (J-014).

Usage: gd_names.py <install>/romfs <out.tsv> [--main <main.bin flat image>]

GameData/GameDataList.Product.140.byml.zs holds every flag by hash only (murmur3, seed 0). This collects every
identifier-like string from the game's AI graphs, event flows, BYML/BGYML files and actor packs (members one level
deep), plus `main` if given, hashes them, and names what matches. Struct members are named `Struct.member` (the
member's own entry is murmur3 of that). Quest enums are `Step_<quest>` (one per row of RSDB/Challenge).
Writes one row per flag: type, hash, name ('' if unresolved), parent struct, save file index, reset type, values
(enums). About 18,800 of 35,479 flags resolve this way (Saito's run, 2026-11-24); 64-bit placement keys
(Bool64bitKey, 130,375) are actor instance hashes, not names, and are counted only.

Needs: Python 3.10+ with `zstandard`, or Python 3.14+ (its own `compression.zstd`); byml_rw.py beside this file. Runs ~2 min on 15 processes.
"""
import json, os, re, struct, sys
from multiprocessing import Pool
try:                                   # PyPI zstandard if present, else Python 3.14's own compression.zstd
    import zstandard as _zs
except ImportError:
    _zs = None
    from compression import zstd as _cz
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import byml_rw

RX = re.compile(rb'[A-Za-z_][A-Za-z0-9_.\-:/]{2,95}')
EXTS = ('.ainb', '.bfevfl', '.byml', '.bgyml', '.pack', '.blarc', '.sarc', '.bfarc')
ROOT = None; IDX = None; DICTS = None


def mm3(s, seed=0):
    data = s.encode('latin1'); h = seed; c1, c2 = 0xcc9e2d51, 0x1b873593
    n = len(data) // 4
    for i in range(n):
        k = int.from_bytes(data[i * 4:i * 4 + 4], 'little')
        k = (k * c1) & 0xffffffff; k = ((k << 15) | (k >> 17)) & 0xffffffff; k = (k * c2) & 0xffffffff
        h ^= k; h = ((h << 13) | (h >> 19)) & 0xffffffff; h = (h * 5 + 0xe6546b64) & 0xffffffff
    t = data[n * 4:]; k = 0
    for i, b in enumerate(t): k |= b << (8 * i)
    if t:
        k = (k * c1) & 0xffffffff; k = ((k << 15) | (k >> 17)) & 0xffffffff; k = (k * c2) & 0xffffffff; h ^= k
    h ^= len(data); h ^= h >> 16; h = (h * 0x85ebca6b) & 0xffffffff; h ^= h >> 13; h = (h * 0xc2b2ae35) & 0xffffffff
    return h ^ (h >> 16)


def sarc_members(d):
    if d[:4] != b'SARC': return []
    try:
        n = struct.unpack_from('<H', d, 0x1a)[0]; ds = struct.unpack_from('<I', d, 0xc)[0]
        return [d[ds + s:ds + e] for _, _, s, e in (struct.unpack_from('<IIII', d, 0x20 + i * 16) for i in range(n))]
    except struct.error:
        return []


def init(root):
    global ROOT, IDX
    ROOT = root
    IDX = {e['path']: (e['offset'], e['size']) for e in json.load(open(f'{root}/index.json'))['files']}


def raw(path):
    off, size = IDX[path]
    with open(f'{ROOT}/romfs.bin', 'rb') as f:
        f.seek(off); return f.read(size)


def _dict_id(raw_dict):
    return struct.unpack_from('<I', raw_dict, 4)[0] if raw_dict[:4] == b'\x37\xa4\x30\xec' else 0


def _decompress(data, raw_dict=None):
    if _zs is not None:
        dz = _zs.ZstdDecompressor(dict_data=_zs.ZstdCompressionDict(raw_dict)) if raw_dict else _zs.ZstdDecompressor()
        return dz.decompress(data, max_output_size=1 << 30)
    return _cz.decompress(data, zstd_dict=_cz.ZstdDict(raw_dict) if raw_dict else None)


def _frame_dict_id(data):
    if _zs is not None: return _zs.get_frame_parameters(data).dict_id
    return _cz.get_frame_info(data).dictionary_id


def dicts():
    global DICTS
    if DICTS is None:
        pack = _decompress(raw('Pack/ZsDic.pack.zs'))
        DICTS = {_dict_id(m): m for m in sarc_members(pack) if _dict_id(m)}
    return DICTS


def get(path):
    d = raw(path)
    if not path.endswith('.zs'): return d
    did = _frame_dict_id(d)
    return _decompress(d, dicts()[did] if did else None)


def strs(d, out, depth=0):
    for m in sarc_members(d):
        if m[:4] != b'\x28\xb5\x2f\xfd' and depth < 2: strs(m, out, depth + 1)
    out.update(RX.findall(d))


def work(p):
    out = set()
    try: strs(get(p), out)
    except Exception: pass
    return out


def main():
    a = sys.argv[1:]
    if len(a) < 2: sys.exit(__doc__)
    root, out = a[0], a[1]
    mainbin = a[a.index('--main') + 1] if '--main' in a else None
    init(root)
    sel = [p for p in IDX if any(x in p for x in EXTS)]
    cands = set()
    with Pool(15, initializer=init, initargs=(root,)) as pool:
        for s in pool.imap_unordered(work, sel, chunksize=64): cands |= s
    if mainbin: cands.update(RX.findall(open(mainbin, 'rb').read()))
    words = set()
    for b in cands:
        s = b.decode('latin1'); words.add(s); words.update(re.split(r'[/:]', s)); words.add(s.split('.')[0])
    g = byml_rw.read(get('GameData/GameDataList.Product.140.byml.zs'))['Data']
    for row in byml_rw.read(get('RSDB/Challenge.Product.143.rstbl.byml.zs')):
        m = re.search(r'Challenge/(.*?)\.game', row['__RowId'])
        if m: words.add('Step_' + m.group(1))
    want = {e['Hash'] for t, l in g.items() if t != 'Bool64bitKey' for e in l}
    short_want = {m['Hash'] for e in g['Struct'] for m in e['DefaultValue']}
    names, short = {}, {}
    for s in words:
        h = mm3(s)
        if h in want: names.setdefault(h, s)
        if h in short_want: short.setdefault(h, s)
    parent = {}
    for _ in range(4):   # nested structs: repeat so deeper levels get their parents' names
        for e in g['Struct']:
            sn = names.get(e['Hash'])
            for m in e['DefaultValue']:
                parent[m['Value']] = e['Hash']
                if sn and m['Value'] not in names and m['Hash'] in short:
                    full = f"{sn}.{short[m['Hash']]}"
                    if mm3(full) == m['Value']: names[m['Value']] = full
    with open(out, 'w') as f:
        f.write('type\thash\tname\tparent\tsave_file\treset_type\tvalues\n')
        for t, l in g.items():
            if t == 'Bool64bitKey':
                continue
            for e in l:
                p = parent.get(e['Hash'])
                vals = '|'.join(e.get('RawValues', []))
                f.write(f"{t}\t{e['Hash']:08x}\t{names.get(e['Hash'], '')}\t"
                        f"{names.get(p, '%08x' % p) if p else ''}\t{e['SaveFileIndex']}\t{e['ResetTypeValue']}\t{vals}\n")
    print(f'{len(names)} of {len(want)} flags named; Bool64bitKey (placement keys, not named): {len(g["Bool64bitKey"])}')


if __name__ == '__main__':
    main()
