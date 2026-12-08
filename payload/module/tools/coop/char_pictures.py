#!/usr/bin/env python3
"""char_pictures.py: small pictures of the co-op characters for the launcher (PROP-012), from the player's own game files.

    char_pictures.py ROMFS_DIR [--height N] [--out DIR]   extract them all (prints each PNG), for a check by hand

The pictures are the game's character directory art (UI/Tex/CharaDirectory/<npc>_Picture.bntx.zs, 1310x1080 ASTC 4x4),
read from the install's romfs (romfs.bin + index.json, as gd_names.py does), decoded by ARM's astcenc (the setup's
bin/astcenc; TOTK_ASTCENC or PATH otherwise), cropped to the character and scaled down, then cached as PNG in
~/.cache/totk-coop/chars/<romfs hash>/ (Tk reads PNG itself: no PIL needed). Nothing from the game is shipped.
The game has no directory picture of Link, Yona or Zelda's Hyrule dress: those have none here (the launcher shows a name card).
"""
import os, shutil, struct, subprocess, sys, tempfile, zlib
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))

# coop_character id -> the character directory's picture (checked by eye, 2026-11-30)
PICTURES = {
    'zelda': 'Dm_Npc_Zelda_Search_Improve',
    'tulin': 'Npc_HighMountain001_Normal',
    'riju': 'Npc_oasis003_Normal',
    'purah': 'Npc_AncientDoctor',            # grown-up Purah (Npc_Scientist_W_Lady, the co-op model)
    'teba': 'Npc_ValleyVillage010_Normal',
    'mineru': 'Dm_Npc_Raumi',                # her spirit form, as the co-op model
}
CACHE = Path(os.environ.get('XDG_CACHE_HOME') or Path.home() / '.cache') / 'totk-coop' / 'chars'
ASTC_4X4 = 0x2d


def astcenc():
    exe = 'astcenc.exe' if os.name == 'nt' else 'astcenc'   # TASK-150: Windows
    for c in (os.environ.get('TOTK_ASTCENC'), HERE.parent.parent / 'bin' / exe, shutil.which('astcenc')):
        if c and Path(c).is_file() and os.access(c, os.X_OK):
            return str(c)
    return None


def romfs_id(romfs):
    """The first 16 hex digits of the romfs hash (index.json's header), so a different game dump gets its own cache."""
    try:
        head = open(Path(romfs) / 'index.json', 'rb').read(400).decode('latin1')
        i = head.index('"romfs_sha256"')
        return head[head.index('"', i + 15) + 1:][:16]
    except (OSError, ValueError):
        return 'unknown'


def cached(romfs, char, height):
    p = CACHE / romfs_id(romfs) / f'{char}-{height}.png'
    return p if p.is_file() else None


# ---- BNTX (one BRTI, block-linear ASTC; the same reading as the map tools' bntx.py)

def _brti(data):
    assert data[:4] == b'BNTX', 'not a BNTX'
    o = data.index(b'BRTI')
    tile_mode, = struct.unpack_from('<H', data, o + 0x12)
    fmt, = struct.unpack_from('<I', data, o + 0x1C)
    w, h = struct.unpack_from('<ii', data, o + 0x24)
    layout, = struct.unpack_from('<i', data, o + 0x34)
    ptrs, = struct.unpack_from('<Q', data, o + 0x70)
    off, = struct.unpack_from('<Q', data, ptrs)
    return w, h, fmt >> 8, fmt & 0xFF, 1 << (layout & 7), off, tile_mode


def _linear_blocks(data, bw, bh, block_height, off):
    """ASTC blocks (16 bytes) of mip 0 in row order, from the Tegra block-linear layout."""
    gobs_w = (bw * 16 + 63) // 64
    out = bytearray(bw * bh * 16)
    o = 0
    for y in range(bh):
        row = (y // (8 * block_height)) * 512 * block_height * gobs_w + (y % (8 * block_height) // 8) * 512 \
            + ((y % 8) // 2) * 64 + (y % 2) * 16
        for x in range(bw):
            xb = x * 16
            a = off + row + (xb // 64) * 512 * block_height + ((xb % 64) // 32) * 256 + ((xb % 32) // 16) * 32
            out[o:o + 16] = data[a:a + 16]
            o += 16
    return bytes(out)


def decode(bntx_bytes, exe):
    """(width, height, RGBA bytes) of the texture's mip 0."""
    w, h, fmt, ftype, bhgt, off, tile = _brti(bntx_bytes)
    assert fmt == ASTC_4X4 and tile == 0, 'not a block-linear ASTC 4x4 texture'
    bw, bh = (w + 3) // 4, (h + 3) // 4
    head = b'\x13\xab\xa1\x5c' + bytes([4, 4, 1]) + w.to_bytes(3, 'little') + h.to_bytes(3, 'little') + (1).to_bytes(3, 'little')
    with tempfile.TemporaryDirectory() as td:
        a, d = Path(td) / 't.astc', Path(td) / 't.dds'
        a.write_bytes(head + _linear_blocks(bntx_bytes, bw, bh, bhgt, off))
        subprocess.run([exe, '-ds' if ftype == 6 else '-dl', str(a), str(d)], check=True, stdout=subprocess.DEVNULL,
                       stderr=subprocess.DEVNULL, **({'creationflags': subprocess.CREATE_NO_WINDOW} if os.name == 'nt' else {}))
        dds = d.read_bytes()
    px = dds[-w * h * 4:]   # astcenc's uncompressed DDS: a 128-byte header (148 with DX10), then RGBA8 rows
    assert len(px) == w * h * 4, 'unexpected DDS from astcenc'
    return w, h, px


def crop_scale(w, h, px, height):
    """The opaque part (alpha > 16), with a small margin, scaled (box filter) to the given height."""
    rows = [y for y in range(h) if max(px[y * w * 4 + 3:(y + 1) * w * 4:4]) > 16]
    if not rows:
        return 1, 1, bytes(4)
    y0, y1 = rows[0], rows[-1] + 1
    cols = bytearray(w)
    for y in range(y0, y1):
        a = px[y * w * 4 + 3:(y + 1) * w * 4:4]
        for x in (i for i, v in enumerate(a) if v > 16):
            cols[x] = 1
    x0 = cols.index(1)
    x1 = w - cols[::-1].index(1)
    m = max(4, (y1 - y0) // 40)
    x0, y0, x1, y1 = max(0, x0 - m), max(0, y0 - m), min(w, x1 + m), min(h, y1 + m)
    s = (y1 - y0) / height
    ow, oh = max(1, round((x1 - x0) / s)), height
    out = bytearray(ow * oh * 4)
    for oy in range(oh):
        sy0, sy1 = y0 + int(oy * s), max(y0 + int(oy * s) + 1, y0 + int((oy + 1) * s))
        for ox in range(ow):
            sx0, sx1 = x0 + int(ox * s), max(x0 + int(ox * s) + 1, x0 + int((ox + 1) * s))
            r = g = b = a = n = 0
            for sy in range(sy0, min(sy1, h)):
                base = sy * w * 4
                for sx in range(sx0, min(sx1, w)):
                    i = base + sx * 4
                    al = px[i + 3]
                    r += px[i] * al; g += px[i + 1] * al; b += px[i + 2] * al; a += al; n += 1
            o = (oy * ow + ox) * 4
            if a:
                out[o:o + 4] = bytes((r // a, g // a, b // a, a // n))
    return ow, oh, bytes(out)


def write_png(path, w, h, px):
    def chunk(t, d):
        return struct.pack('>I', len(d)) + t + d + struct.pack('>I', zlib.crc32(t + d) & 0xffffffff)
    raw = b''.join(b'\0' + px[y * w * 4:(y + 1) * w * 4] for y in range(h))
    data = b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 6, 0, 0, 0)) + \
        chunk(b'IDAT', zlib.compress(raw, 9)) + chunk(b'IEND', b'')
    tmp = Path(str(path) + '.tmp')
    tmp.write_bytes(data)
    tmp.replace(path)


def extract_all(romfs, height, log=print):
    """Every character's picture into the cache (those already there are kept). Returns {char: png path}; raises with a
    reason when it can't (no astcenc, no romfs)."""
    exe = astcenc()
    if not exe:
        raise RuntimeError('no astcenc (the setup\'s bin/astcenc, TOTK_ASTCENC or PATH)')
    if not (Path(romfs) / 'romfs.bin').is_file():
        raise RuntimeError(f'no romfs.bin in {romfs}')
    out_dir = CACHE / romfs_id(romfs)
    out_dir.mkdir(parents=True, exist_ok=True)
    res, todo = {}, []
    for ch in PICTURES:
        p = out_dir / f'{ch}-{height}.png'
        if p.is_file():
            res[ch] = p
        else:
            todo.append(ch)
    if todo:
        import gd_names   # the romfs reader (romfs.bin + index.json, the game's zstd dictionaries)
        gd_names.init(str(romfs))
        for ch in todo:
            w, h, px = decode(gd_names.get(f'UI/Tex/CharaDirectory/{PICTURES[ch]}_Picture.bntx.zs'), exe)
            p = out_dir / f'{ch}-{height}.png'
            write_png(p, *crop_scale(w, h, px, height))
            res[ch] = p
            log(f'char_pictures: {ch} -> {p}')
    return res


if __name__ == '__main__':
    a = sys.argv[1:]
    if not a or a[0] in ('-h', '--help'):
        print(__doc__)
        sys.exit(0)
    height = int(a[a.index('--height') + 1]) if '--height' in a else 170
    if '--out' in a:
        CACHE = Path(a[a.index('--out') + 1])
    for ch, p in extract_all(a[0], height).items():
        print(ch, p)
