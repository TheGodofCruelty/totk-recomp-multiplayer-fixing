"""The game draws a chosen story character as the player (PROP-007 / TASK-064): builds, from the player's own game files,
the files runtime/char_model.c serves.

    python tools/char_model.py <romfs dir> <out dir> [character ...]

For each character (CHARS; all when none are named) <out dir>/<id>.bfres.mc: the character's model, served by the
runtime in place of Model/Link.Link_RaulSkin.bfres.mc for a session started with that character chosen. Made from the
RomFS's Model/<npc>.bfres.mc in five steps:
1. the BFRES body comes out of its MeshCodec package (a 12-byte header, then a magicless zstd frame of the body; the
   vertex and index data follow in the package's FMSH section, which is carried over unchanged);
2. Link's skeleton bones the character lacks are appended (extend_skeleton): Link's player code, physics and helper
   bones look his bones up by name, and the game hangs at boot without them. Her own bones keep their indices, so her
   shapes, skinning and materials stay byte for byte; each added bone gets its parent by name and Link's local
   transform, and is not used for skinning. The new bone array, its name dictionary (Nintendo's patricia trie, dict_nodes,
   checked equal to the game's own on Link's and Tulin's skeletons) and the new names go in one block before the
   relocation table, padded so the file grows by a multiple of GROW_ALIGN: the game's MeshCodec decoder places the mesh
   data at absolute alignments after the body's declared size, and any other growth shifts it against the body's
   buffer offsets;
3. the model inside is renamed Link_RaulSkin (rename_model, in place; a model whose own name is shorter, Mineru's
   Npc_Raumi, gets the name in the block of 2.): the game finds the model the player's actor names in the file's model
   dictionary (main+0x7bd7b0) before it uses the file;
4. the hair materials are renamed (rename_materials, Mt_Hair -> Ch_Hair, in place, same length): Player.pack's
   EquipmentUserParam names the player model's material groups that head pieces hide (G_Head = Mt_Hair, Mt_Hairband,
   hidden by most hats and by Link's own hair Armor_999_Head, worn whenever the head slot is empty). Link's model has no
   Mt_Hair (his hair is that separate piece), but Zelda's, Riju's, Purah's and Mineru's have: they were bald (Saito
   2026-11-30; only Armor_1093_Head, which hides by its own list, kept the hair). Under another name a hide finds
   nothing, as on Link;
5. the body is packed again with the original's FMSH section (repack, as McSharp's McEncoder.Repack does).

Also <out dir>/Player.AnimationParam.bgyml: Player.pack's AnimationParam with IsRetarget / RetargetModel Skeleton on its
skeletal animation projects (Player_Animation, Player_Demo_Animation; Player_Skin_Animation has material animations
only and no Skeleton file). NPCs carry the same flags: Link's animations then keep the model's own bone lengths.
Without them a character's eyes ended up inside her head and she stood at Link's hip height (her legs are shorter).
Link with the flags looks and moves as without them (seen in game, 2026-11-27), so the runtime puts the member in
every time the character files are there. And <out dir>/Player.EquipmentUserParam.bgyml: Player.pack's
EquipmentUserParam with every material its hide groups name (HiddenMaterialGroupList) renamed <name>_Link, a name no model
has; the runtime puts it in only for a session that draws a character. Head pieces hide groups of the player's own model by
name (HideMaterialGroupNameList): G_Head (hair; see 4.), G_Head_All (masks, full helmets: eyes, eyelashes, face, earring,
hair), G_Face_Only, G_EyeBrow, G_Earring. Link's model has those materials or not as his pieces expect; a character's
model has her own of the same names, so a mask took Riju's eyes and eyelashes (Saito 2026-11-30). Renaming her materials
instead would cut off Link's material animations that drive Mt_Eyeball_L/R (Player_Animation) and Mt_Face, Mt_Head
(Player_Skin_Animation) by name. The groups keep their names (a piece's lookup still finds them) and their lists their
length; they hide nothing on her. And <out dir>/characters.txt: per line `id<TAB>decoded size<TAB>her own
model<TAB>its decoded size`: the runtime raises the resource size table's entry for Link's model to the chosen
character's own entry grown by what this tool added (the generic rule from Link's entry gave 2.4 MB for the dress and
the game stayed on a black screen at boot), and a first line `link<TAB>decoded size` for Link's own model.

And <out dir>/<id>.palm, for co-op: the others draw this player as a figure posed by Link's skinning palette, which the
runtime reads from the drawn model (runtime/player_read.c game_player_body). With the character drawn, that palette is
hers (her bones, her bind pose), so the runtime rebuilds Link's from it with this table (palm): per entry of Link's
palette, the entry of hers it comes from and a 3x4 matrix C, Link's entry = hers x C. A palette entry is the bone's pose
times its inverse bind (smooth) or the pose itself (rigid); a bone of Link's she has no entry for is placed from its
nearest ancestor she has, with Link's own bind offset from it (it moves rigidly with that ancestor). Hers e of bone a,
Link's k of bone n: C = Xh x inverse(B_a) x B_n x Yl with B Link's bind world matrices, Xh = inverse of her inverse bind
of e (smooth) or the identity (rigid), Yl = Link's inverse bind of k (smooth) or the identity (rigid). Layout
(little-endian): b'CPAL', u32 1, u32 Link's entry count, u32 her entry count, per Link entry i32 her entry and 12 floats
(row-major 3x4).
"""
import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))
import bfres           # noqa: E402
import byml_rw         # noqa: E402
import link_figure as lf   # noqa: E402

try:
    from compression import zstd as _zstd   # Python 3.14 (the release's own Python)
except ImportError:  # pragma: no cover
    _zstd = None

# id -> the character's model (Model/<name>.bfres.mc); the ids are coop_character's values
CHARS = {
    'zelda': 'Npc_Zelda_Search_Improve.Npc_Zelda_Search_Improve',
    'zelda_dress': 'Npc_Zelda_AncientHyrule.Npc_Zelda_AncientHyrule',
    'riju': 'Npc_Gerudo_Queen_Young.Npc_Gerudo_Queen_Young',
    'tulin': 'Npc_Rito_Moto_Young.Npc_Rito_Moto_Young',
    'purah': 'Npc_Scientist_W_Lady.Npc_Scientist_W_Lady',
    'teba': 'Npc_Rito_Teba.Npc_Rito_Teba',
    'yona': 'Npc_Zora_Princess.Npc_Zora_Princess',
    'mineru': 'Npc_Raumi.Npc_Raumi',   # her Zonai spirit form: the construct (Npc_RaumiGolem_Sage) has no humanoid skeleton
}
# Not here: Hestu (Npc_Korogu_Minister: 32 bones, none of Link's limbs by name, so Link's animations cannot move him) and
# Josha (UMii_Hylia_B: assembled at run time from shared body, head, hair and outfit parts, no model of her own).
LINK = 'Link.Link_RaulSkin'
LINK_MODEL = 'Link_RaulSkin'   # the model name inside a character's file: the one the player's actor asks for
BONE = 0x58                 # a BFRES v10 bone
GROW_ALIGN = 0x10000        # the file grows by a multiple of this (see 2.)
MC_MAGIC, FMSH_MAGIC = 0x4b50434d, 0x48534d46
ZSTD_MAGIC = b'\x28\xb5\x2f\xfd'
PLAYER_PACK = 'Pack/Actor/Player.pack.zs'
ANIM_PARAM = 'Component/AnimationParam/Player.engine__component__AnimationParam.bgyml'
NO_RETARGET = {'Player_Skin_Animation'}
EQUIP_PARAM = 'Component/EquipmentUserParam/Player.game__component__EquipmentUserParam.bgyml'
NO_MATERIAL = '_Link'       # appended to each material a hide group names (see the header)


# ---- MeshCodec packages (.bfres.mc)
def mc_body(pkg):
    """The BFRES body of a MeshCodec package (up to its declared size; the mesh data are not unpacked)."""
    magic, _ver, _flags = struct.unpack_from('<III', pkg, 0)
    if magic != MC_MAGIC:
        raise ValueError('not a MeshCodec package')
    d = _zstd.ZstdDecompressor()
    return d.decompress(ZSTD_MAGIC + bytes(pkg[12:]))   # the frame ends before the FMSH section; the rest is ignored


def fmsh_at(pkg):
    """Offset of the package's FMSH section (McSharp FindFmshOffset: the magic, then a plausible header)."""
    for i in range(12, len(pkg) - 0x20, 4):
        if struct.unpack_from('<I', pkg, i)[0] != FMSH_MAGIC:
            continue
        ia, va = pkg[i + 0x18], pkg[i + 0x19]
        if ia and va and not ia & (ia - 1) and not va & (va - 1):
            return i
    raise ValueError('no FMSH section')


def repack(orig_pkg, body):
    """body packed with orig_pkg's FMSH section (McSharp McEncoder.Repack / CompressMcWithFmsh)."""
    f = fmsh_at(orig_pkg)
    fmsh = bytes(orig_pkg[f:])
    ia, va = fmsh[0x18], fmsh[0x19]
    idx_out, vtx_out = struct.unpack_from('<II', fmsh, 0x10)
    up = lambda v, a: (v + a - 1) & ~(a - 1)   # noqa: E731
    declared = struct.unpack_from('<I', body, 0x1c)[0]
    total = up(up(up(declared, 8) + 0x120, max(ia, va)) + idx_out, va) + vtx_out
    shift = 12
    flags = ((up(total, 1 << shift) >> shift) << 5) | shift | 0x10   # size, alignment shift, mesh section
    c = _zstd.ZstdCompressor(options={_zstd.CompressionParameter.compression_level: 16,
                                      _zstd.CompressionParameter.content_size_flag: 0,
                                      _zstd.CompressionParameter.checksum_flag: 0})
    frame = c.compress(body, mode=_zstd.ZstdCompressor.FLUSH_FRAME)
    assert frame[:4] == ZSTD_MAGIC
    out = bytearray(struct.pack('<IBBHI', MC_MAGIC, 1, 1, 0, flags) + frame[4:])   # magicless frame
    while len(out) % 4:
        out.append(0)
    return bytes(out + fmsh), total


# ---- BFRES dictionaries: Nintendo's patricia trie (port of KillzXGaming/BfresLibrary ResDictUpdate.cs, MIT)
def _bits(name):
    v = 0
    for b in name.encode():
        v = (v << 8) | b
    return v


def _bit(n, b):
    return 0 if b < 0 else (n >> b) & 1


def _first1(n):
    for i in range(max(n.bit_length(), 1)):
        if (n >> i) & 1:
            return i
    raise ValueError('no set bit')


def _mismatch(a, b):
    for i in range(max(a.bit_length(), b.bit_length(), 1)):
        if ((a >> i) & 1) != ((b >> i) & 1):
            return i
    return -1


class _Node:
    __slots__ = ('child', 'parent', 'bit', 'data')

    def __init__(self, data, bit, parent):
        self.data, self.bit, self.parent = data, bit, parent
        self.child = [self, self]


def dict_nodes(keys):
    """[(reference, left, right)] of a dictionary of keys: the root first, then one per key in order."""
    root = _Node(0, -1, None)
    root.parent = root
    entries = {0: (0, root)}
    for k in keys:
        data = _bits(k)
        if root.child[0] is root:
            cur = root
        else:
            node = root.child[0]
            while True:
                prev = node
                node = node.child[_bit(data, node.bit)]
                if node.bit <= prev.bit:
                    break
            cur = prev
        bit = _mismatch(cur.data, data)
        while bit < cur.parent.bit:
            cur = cur.parent
        if bit < cur.bit:
            new = _Node(data, bit, cur.parent)
            new.child[_bit(data, bit) ^ 1] = cur
            cur.parent.child[_bit(data, cur.parent.bit)] = new
            cur.parent = new
        elif bit > cur.bit:
            new = _Node(data, bit, cur)
            new.child[_bit(data, bit) ^ 1] = cur if _bit(cur.data, bit) == (_bit(data, bit) ^ 1) else root
            cur.child[_bit(data, cur.bit)] = new
        else:
            nb = _first1(data)
            if cur.child[_bit(data, bit)] is not root:
                nb = _mismatch(cur.child[_bit(data, bit)].data, data)
            new = _Node(data, nb, cur)
            new.child[_bit(data, nb) ^ 1] = cur.child[_bit(data, bit)]
            cur.child[_bit(data, bit)] = new
        entries[data] = (len(entries), new)
    out = []
    for _data, (_idx, n) in entries.items():
        byte = n.bit // 8 if n.bit >= 0 else -1
        ref = (((byte << 3) | (n.bit - 8 * byte)) & 0xffffffff) if n.bit >= 0 else 0xffffffff
        out.append((ref, entries[n.child[0].data][0], entries[n.child[1].data][0]))
    return out


# ---- BFRES v10 skeleton
def _str(d, off):
    n = struct.unpack_from('<H', d, off)[0]
    return d[off + 2:off + 2 + n].decode()


def _skeleton(d):
    model = struct.unpack_from('<Q', d, 0x28)[0]
    assert d[model:model + 4] == b'FMDL'
    skel = struct.unpack_from('<Q', d, model + 0x18)[0]
    assert d[skel:skel + 4] == b'FSKL'
    bdict, bvals = struct.unpack_from('<QQ', d, skel + 8)
    nb = struct.unpack_from('<H', d, skel + 0x38)[0]
    bones = [bytes(d[bvals + BONE * i:bvals + BONE * (i + 1)]) for i in range(nb)]
    return skel, bdict, bvals, bones, [_str(d, struct.unpack_from('<Q', b, 0)[0]) for b in bones]


def _rlt(d):
    rlt = struct.unpack_from('<I', d, 0x18)[0]
    assert d[rlt:rlt + 4] == b'_RLT'
    _pos, ns = struct.unpack_from('<II', d, rlt + 4)
    secs = [list(struct.unpack_from('<QIIii', d, rlt + 0x10 + 0x18 * i)) for i in range(ns)]
    eo = rlt + 0x10 + 0x18 * ns
    ents = [list(struct.unpack_from('<IHBB', d, eo + 8 * i)) for i in range(sum(s[4] for s in secs))]
    return rlt, secs, ents, eo + 8 * len(ents)


def _relocated(ents):
    out = []
    for pos, structs, offsets, padding in ents:
        p = pos
        for _ in range(structs):
            for _ in range(offsets):
                out.append(p)
                p += 8
            p += 8 * padding
    return out


def extend_skeleton(body, link_body, model_name=None):
    """body with link_body's bones it lacks appended (see 2.); (new body, names of the added bones). model_name: also a
    name for the model longer than its own, written into the new block (rename_model writes a shorter one in place)."""
    d = bytearray(body)
    skel, bdict, bvals, bones, names = _skeleton(d)
    _, _, _, lbones, lnames = _skeleton(link_body)
    rlt, secs, ents, rlt_end = _rlt(d)
    if rlt_end != struct.unpack_from('<I', d, 0x1c)[0]:
        raise ValueError('the relocation table does not end the body')
    reloc = _relocated(ents)
    rset = set(reloc)
    # which 8-byte slots of a bone and of a dictionary node the table relocates (as the character's own file does)
    bone_rel = sorted({p - bvals - BONE * ((p - bvals) // BONE) for p in rset if bvals <= p < bvals + BONE * len(bones)})
    cnt = struct.unpack_from('<i', d, bdict + 4)[0]
    node_rel = sorted({(p - bdict - 8) % 16 for p in rset if bdict + 8 <= p < bdict + 8 + 16 * (cnt + 1)})
    root_key_rel = (bdict + 16) in rset
    have = set(names)
    missing = [i for i, n in enumerate(lnames) if n not in have]
    at = rlt                                   # the new block goes right before the relocation table
    blob = bytearray()

    def align(a):
        while len(blob) % a:
            blob.append(0)

    name_off = {}
    for i in missing:
        align(8)
        name_off[lnames[i]] = at + len(blob)
        nm = lnames[i].encode()
        blob += struct.pack('<H', len(nm)) + nm + b'\0'
    if model_name:
        align(8)
        model_name_at = at + len(blob)
        nm = model_name.encode()
        blob += struct.pack('<H', len(nm)) + nm + b'\0'
    align(8)
    arr = at + len(blob)
    all_names = list(names)
    index_of = {n: i for i, n in enumerate(names)}
    for b in bones:
        blob += b
    for i in missing:
        lb = bytearray(lbones[i])
        lparent = struct.unpack_from('<h', lb, 0x22)[0]
        pname = lnames[lparent] if lparent >= 0 else None
        if pname is not None and pname not in index_of:
            raise ValueError(f'{lnames[i]}: parent {pname} is neither hers nor added before it')
        struct.pack_into('<Q', lb, 0, name_off[lnames[i]])
        struct.pack_into('<QQQ', lb, 8, 0, 0, 0)                     # no user data
        struct.pack_into('<Hhhh', lb, 0x20, len(all_names), index_of[pname] if pname else -1, -1, -1)
        struct.pack_into('<H', lb, 0x2a, 0)                           # user data count
        blob += lb
        index_of[lnames[i]] = len(all_names)
        all_names.append(lnames[i])
    align(8)
    dic = at + len(blob)
    root_key = struct.unpack_from('<Q', d, bdict + 16)[0]
    blob += struct.pack('<Ii', 0, len(all_names))
    for k, (ref, left, right) in enumerate(dict_nodes(all_names)):
        if k == 0:
            kp = root_key
        else:
            n = all_names[k - 1]
            kp = struct.unpack_from('<Q', bones[index_of[n]], 0)[0] if index_of[n] < len(bones) else name_off[n]
        blob += struct.pack('<IHHQ', ref, left, right, kp)
    align(8)
    struct.pack_into('<QQ', d, skel + 8, dic, arr)
    struct.pack_into('<H', d, skel + 0x38, len(all_names))
    new_slots = [arr + BONE * b + r for b in range(len(all_names)) for r in bone_rel]
    new_slots += [dic + 8 + 16 * k + r for k in range(len(all_names) + 1) if k or root_key_rel for r in node_rel]
    new_ents = []
    for p in sorted(new_slots):
        if new_ents and new_ents[-1][0] + 8 * new_ents[-1][2] == p and new_ents[-1][2] < 255:
            new_ents[-1][2] += 1
        else:
            new_ents.append([p, 1, 1, 0])
    blob += bytes((-(len(blob) + 8 * len(new_ents))) % GROW_ALIGN)
    delta = len(blob) + 8 * len(new_ents)
    for p in reloc:                            # pointers past the insertion point move with it
        if p in (skel + 8, skel + 0x10):       # (the skeleton header's own, already into the new block)
            continue
        v = struct.unpack_from('<Q', d, p)[0]
        if v >= at:
            struct.pack_into('<Q', d, p, v + delta)
    if model_name:   # the model's name and its dictionary key (slots the table relocates already) to the new string
        model = struct.unpack_from('<Q', d, 0x28)[0]
        mdic = struct.unpack_from('<Q', d, 0x30)[0]
        if struct.unpack_from('<i', d, mdic + 4)[0] != 1:
            raise ValueError('more than one model in the file')
        struct.pack_into('<Q', d, model + 8, model_name_at)
        struct.pack_into('<Q', d, mdic + 32, model_name_at)
        for k, (ref, left, right) in enumerate(dict_nodes([model_name])):
            struct.pack_into('<IHH', d, mdic + 8 + 16 * k, ref, left, right)
    n0 = secs[0][4]
    ents = ents[:n0] + new_ents + ents[n0:]
    secs[0][2] = at + len(blob) - secs[0][1]   # section 0 covers the new block too
    for s in secs[1:]:
        s[1] += len(blob)
        s[3] += len(new_ents)
    secs[0][4] += len(new_ents)
    new_rlt = at + len(blob)
    out = bytearray(d[:at]) + blob
    out += b'_RLT' + struct.pack('<II', new_rlt, len(secs)) + bytes(4)
    for s in secs:
        out += struct.pack('<QIIii', *s)
    for e in ents:
        out += struct.pack('<IHBB', *e)
    struct.pack_into('<I', out, 0x18, new_rlt)
    struct.pack_into('<I', out, 0x1c, len(out))
    return bytes(out), [lnames[i] for i in missing]


def zero_like_link(body, link_body):
    """body with each bone that Link's skeleton holds at the origin of its parent (bind translation 0) but hers does not moved
    there, its offset handed to its direct children (their world bind places stay the same: the bone has no skin, no rotation and
    scale 1, so a child's place is the parent's plus its own translation). (new body, [(bone, offset)]).
    Why: many of Link's animations write such a bone's translation as 0 (Face_Root: 546 of the 571 cutscene animations, and
    gameplay's Purah Pad, eating, scope faces); a retarget scales lengths and cannot turn a 0 into her offset, so her Face_Root
    landed on the head joint and the eyeballs (skinned rigidly under it) sank 3-4 cm into the face (Yona, Mineru in cutscenes,
    Saito 2026-11-30; Fable charmodel-cutscene-re). Other characters already match Link: their files stay byte-identical."""
    d = bytearray(body)
    _, _, bvals, bones, names = _skeleton(d)
    _, _, _, lbones, lnames = _skeleton(link_body)
    lidx = {n: i for i, n in enumerate(lnames)}
    moved = []
    for i, n in enumerate(names):
        if n not in lidx: continue
        lt = struct.unpack_from('<3f', lbones[lidx[n]], 0x4c)
        t = struct.unpack_from('<3f', d, bvals + BONE * i + 0x4c)
        if max(abs(x) for x in lt) > 1e-6 or max(abs(x) for x in t) <= 1e-6: continue
        smooth, rigid = struct.unpack_from('<hh', d, bvals + BONE * i + 0x24)
        sc = struct.unpack_from('<3f', d, bvals + BONE * i + 0x30)
        rot = struct.unpack_from('<4f', d, bvals + BONE * i + 0x3c)
        if smooth != -1 or rigid != -1 or any(abs(x - 1) > 1e-6 for x in sc) or any(abs(x) > 1e-6 for x in rot[:3]):
            print(f'char_model: {n}: zero in Link\'s skeleton, not in hers, but skinned/rotated/scaled: left as it is')
            continue
        for j in range(len(names)):
            if struct.unpack_from('<h', d, bvals + BONE * j + 0x22)[0] == i:
                c = struct.unpack_from('<3f', d, bvals + BONE * j + 0x4c)
                struct.pack_into('<3f', d, bvals + BONE * j + 0x4c, c[0] + t[0], c[1] + t[1], c[2] + t[2])
        struct.pack_into('<3f', d, bvals + BONE * i + 0x4c, 0.0, 0.0, 0.0)
        fl = struct.unpack_from('<I', d, bvals + BONE * i + 0x2c)[0]
        struct.pack_into('<I', d, bvals + BONE * i + 0x2c, fl | 1 << 27)   # translate-zero, as Link's bone has it
        moved.append((n, t))
    return bytes(d), moved


def rename_model(body, new):
    """body with its only model renamed (see 3.): the name is written over the old one in place."""
    d = bytearray(body)
    model = struct.unpack_from('<Q', d, 0x28)[0]
    dic = struct.unpack_from('<Q', d, 0x30)[0]
    if struct.unpack_from('<i', d, dic + 4)[0] != 1:
        raise ValueError('more than one model in the file')
    at = struct.unpack_from('<Q', d, model + 8)[0]
    if struct.unpack_from('<Q', d, dic + 32)[0] != at:
        raise ValueError('the model dictionary key is not the model name')
    old = struct.unpack_from('<H', d, at)[0]
    nb = new.encode()
    if len(nb) > old:
        raise ValueError(f'{new} is longer than the old name')
    d[at:at + 2 + old + 1] = struct.pack('<H', len(nb)) + nb + bytes(old + 1 - len(nb))
    for k, (ref, left, right) in enumerate(dict_nodes([new])):
        struct.pack_into('<IHH', d, dic + 8 + 16 * k, ref, left, right)
    return bytes(d)


HAIR_RENAMES = {'Mt_Hair': 'Ch_Hair', 'Mt_Hairband': 'Ch_Hairband'}   # see 4. (the G_Head group's materials)


def rename_materials(body, renames=HAIR_RENAMES):
    """(body with the model's materials named in renames renamed in place (same length: no offset moves) and the material
    dictionary's nodes rebuilt, [old names renamed]). The name's string is shared by the dictionary key and the material
    (checked: exactly those two point at it)."""
    d = bytearray(body)
    model = struct.unpack_from('<Q', d, 0x28)[0]
    dic = struct.unpack_from('<Q', d, model + 0x40)[0]
    n = struct.unpack_from('<i', d, dic + 4)[0]
    keys, offs = [], []
    for k in range(1, n + 1):
        so = struct.unpack_from('<Q', d, dic + 8 + 16 * k + 8)[0]
        keys.append(_str(d, so)), offs.append(so)
    old_nodes = [struct.unpack_from('<IHH', d, dic + 8 + 16 * k) for k in range(n + 1)]
    if dict_nodes(keys) != old_nodes:
        raise ValueError('the material dictionary is not as dict_nodes builds it')
    done = []
    for i, k in enumerate(keys):
        new = renames.get(k)
        if not new:
            continue
        if len(new) != len(k) or new in keys:
            raise ValueError(f'{k} -> {new}: not the same length, or taken')
        if bytes(d).count(struct.pack('<Q', offs[i])) != 2:
            raise ValueError(f'{k}: its name is used by more than the dictionary and the material')
        d[offs[i] + 2:offs[i] + 2 + len(k)] = new.encode()
        keys[i] = new
        done.append(k)
    if done:
        for k, (ref, left, right) in enumerate(dict_nodes(keys)):
            struct.pack_into('<IHH', d, dic + 8 + 16 * k, ref, left, right)
    return bytes(d), done


def _skel_of(body):
    model = struct.unpack_from('<Q', body, 0x28)[0]
    r = bfres.Reader(body)
    sk = bfres.read_skeleton(r.at(struct.unpack_from('<Q', body, model + 0x18)[0]))
    if sk['rotation'] != 'euler_xyz':
        raise ValueError('a skeleton with quaternion rotations')
    return sk


def _inv34(m):
    r = [[m[j][i] for j in range(3)] for i in range(3)]   # a rigid transform's inverse needs the full 3x3 inverse
    a = [row[:3] for row in m]
    det = (a[0][0] * (a[1][1] * a[2][2] - a[1][2] * a[2][1]) - a[0][1] * (a[1][0] * a[2][2] - a[1][2] * a[2][0]) +
           a[0][2] * (a[1][0] * a[2][1] - a[1][1] * a[2][0]))
    r = [[(a[(j + 1) % 3][(i + 1) % 3] * a[(j + 2) % 3][(i + 2) % 3] -
           a[(j + 1) % 3][(i + 2) % 3] * a[(j + 2) % 3][(i + 1) % 3]) / det for j in range(3)] for i in range(3)]
    t = [-sum(r[i][k] * m[k][3] for k in range(3)) for i in range(3)]
    return [r[i] + [t[i]] for i in range(3)]


def _m34(f):
    return [list(f[0:4]), list(f[4:8]), list(f[8:12])]


def palette_map(her_body, link_body):
    """The palm table (see the header): [(her entry, C as 12 floats)] per Link entry, and her entry count."""
    hs, ls = _skel_of(her_body), _skel_of(link_body)
    her_entry = {}
    for e, b in enumerate(hs['matrix_to_bone']):
        her_entry.setdefault(hs['bones'][b]['name'], e)
    lb = ls['bones']
    bind = lf.worlds(ls)
    ident = [[1, 0, 0, 0], [0, 1, 0, 0], [0, 0, 1, 0]]
    out = []
    for k, n in enumerate(ls['matrix_to_bone']):
        a = n
        while a >= 0 and lb[a]['name'] not in her_entry:
            a = lb[a]['parent']
        if a < 0:
            raise ValueError(f'no bone of hers above Link\'s {lb[n]["name"]}')
        e = her_entry[lb[a]['name']]
        xh = _inv34(_m34(hs['inverse'][e])) if e < hs['smooth_count'] else ident
        yl = _m34(ls['inverse'][k]) if k < ls['smooth_count'] else ident
        c = lf.mul34(lf.mul34(lf.mul34(xh, _inv34(bind[a])), bind[n]), yl)
        out.append((e, [v for row in c for v in row]))
    return out, len(hs['matrix_to_bone'])


def character_model(romfs, cid, link_body):
    """(package, decoded size, added bones) of character cid served as Link's model."""
    pkg = romfs.read(f'Model/{CHARS[cid]}.bfres.mc')
    if pkg is None:
        raise FileNotFoundError(f'Model/{CHARS[cid]}.bfres.mc is not in the RomFS')
    her = mc_body(pkg)
    model = struct.unpack_from('<Q', her, 0x28)[0]
    own_name_len = struct.unpack_from('<H', her, struct.unpack_from('<Q', her, model + 8)[0])[0]
    longer = len(LINK_MODEL) > own_name_len   # Mineru's Npc_Raumi: the name goes into the new block
    body, added = extend_skeleton(her, link_body, LINK_MODEL if longer else None)
    if not longer:
        body = rename_model(body, LINK_MODEL)
    body, moved = zero_like_link(body, link_body)
    for n, t in moved: print(f'char_model: {cid}: {n} at Link\'s place, its offset {t[0]:.4f} {t[1]:.4f} {t[2]:.4f} given to its children')
    # A face bone whose bind rotation differs from Link's takes Link's (its children, inverse binds and rigid meshes kept in place):
    # Link's animations write Link's local rotation, so Yona's and Mineru's right eyeball (bind turned by pi) faced into the head, and
    # six characters' eyelids sat 10-53 degrees off (Saito 2026-11-30; Fable work/charmodel-bindrot, tools/bindrot.py).
    import bindrot
    body, turned = bindrot.fix_bind_rotations(body, link_body)
    for c in turned:
        if 'skipped' in c: print(f"char_model: {cid}: {c['bone']}: bind rotation differs from Link's, but {c['skipped']}: left as it is")
        else: print(f"char_model: {cid}: {c['bone']} bind rotation made Link's ({c['angle'] * 57.29578:.1f} degrees)" + (f", its mesh on the new bone {c['helper']}" if c['helper'] else ''))
    body, renamed = rename_materials(body)
    for m in renamed: print(f'char_model: {cid}: material {m} renamed {HAIR_RENAMES[m]} (head pieces hide Mt_Hair on the player)')
    out, total = repack(pkg, body)
    if mc_body(out) != body:
        raise ValueError('the repacked body does not unpack to itself')
    palm, her_n = palette_map(her, link_body)
    table = struct.pack('<4sIII', b'CPAL', 1, len(palm), her_n)
    for e, c in palm:
        table += struct.pack('<i12f', e, *c)
    return out, total, added, table


def anim_param(romfs):
    """Player.pack's AnimationParam member with the retarget flags (see the header)."""
    pack = lf.sarc_members(lf.unzstd_file(romfs, lf.zstd_dicts(romfs), PLAYER_PACK))
    doc = byml_rw.read(pack[ANIM_PARAM])
    for r in doc['AnimationResources']:
        if r['ModelProjectName'] not in NO_RETARGET:
            r['IsRetarget'] = True
            r['RetargetModel'] = 'Skeleton'
    out = byml_rw.write(doc)
    assert byml_rw.read(out) == doc
    return out


def equip_param(romfs):
    """Player.pack's EquipmentUserParam member with its hide groups' materials renamed (see the header)."""
    pack = lf.sarc_members(lf.unzstd_file(romfs, lf.zstd_dicts(romfs), PLAYER_PACK))
    doc = byml_rw.read(pack[EQUIP_PARAM])
    groups = doc.get('HiddenMaterialGroupList', [])
    if not groups:
        raise ValueError('Player.pack\'s EquipmentUserParam has no HiddenMaterialGroupList')
    for g in groups:
        g['MaterialNameList'] = [m + NO_MATERIAL for m in g.get('MaterialNameList', [])]
    out = byml_rw.write(doc)
    assert byml_rw.read(out) == doc
    return out


def main(argv):
    if len(argv) < 3 or _zstd is None:
        sys.exit(__doc__ if len(argv) < 3 else 'needs Python 3.14 (compression.zstd)')
    romfs, out = lf.RomFS(argv[1]), Path(argv[2])
    ids = argv[3:] or list(CHARS)
    out.mkdir(parents=True, exist_ok=True)
    link = romfs.read(f'Model/{LINK}.bfres.mc')
    if link is None:
        sys.exit(f'Model/{LINK}.bfres.mc is not in the RomFS')
    link_body = mc_body(link)
    (out / 'Player.AnimationParam.bgyml').write_bytes(anim_param(romfs))
    (out / 'Player.EquipmentUserParam.bgyml').write_bytes(equip_param(romfs))
    flags = struct.unpack_from('<I', link, 8)[0]
    lines = [f'link\t{(flags >> 5) << (flags & 0xf)}']   # the size the package header gives for Link's own model
    for cid in ids:
        try:
            pkg, total, added, palm = character_model(romfs, cid, link_body)
        except (ValueError, FileNotFoundError, AssertionError) as e:
            print(f'  {cid}: {e}; left out')
            (out / f'{cid}.bfres.mc').unlink(missing_ok=True)
            (out / f'{cid}.palm').unlink(missing_ok=True)
            continue
        (out / f'{cid}.bfres.mc').write_bytes(pkg)
        (out / f'{cid}.palm').write_bytes(palm)
        orig = romfs.read(f'Model/{CHARS[cid]}.bfres.mc')
        flags = struct.unpack_from('<I', orig, 8)[0]
        lines.append(f'{cid}\t{total}\t{CHARS[cid]}\t{(flags >> 5) << (flags & 0xf)}')
        print(f'  {cid}: {len(added)} of Link\'s bones added, {len(pkg)} bytes, unpacks to {total}')
    (out / 'characters.txt').write_text(''.join(line + '\n' for line in lines), encoding='utf-8')


if __name__ == '__main__':
    main(sys.argv)
