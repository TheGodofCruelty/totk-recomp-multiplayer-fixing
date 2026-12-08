"""A character's bind rotations made Link's (prototype for tools/char_model.py, see NOTES.md here).

    body, changes = fix_bind_rotations(body, link_body)          # after zero_like_link, before repack

Link's animations write a bone's local rotation as Link's value; the engine's retarget scales lengths and leaves rotations
alone. A bone of hers whose bind rotation differs from Link's therefore sits turned by that difference under every animation
that writes it (Yona's and Mineru's Eyeball_R: 180 degrees; the eyelids of six characters: 10 to 53 degrees).

The rule, for every bone she shares with Link inside the chosen subtrees (roots) whose bind rotation differs from Link's by
more than tol (compared as rotations, so -pi and +pi about one axis are equal):
1. the bone gets Link's rotation (Link's four floats, byte for byte); D = inverse(Link's rotation) x her old rotation is what
   the bone lost;
2. each direct child gets D in front of its local transform (translation D x t, rotation D x R): its world bind is unchanged.
   A child that Link also has is then compared with Link's in its turn (bones are walked parents first), so the difference
   travels down until it reaches bones Link's animations do not write;
3. smooth skin: the bone's inverse bind matrix becomes D x the old one (its world bind turned by inverse(D));
4. rigid skin (vertices in the bone's frame: the eyeballs): the vertex data are NOT in the body. They sit in the package's
   FMSH section, packed by MeshCodec's own codec (codec 2), which char_model.py carries over as it is. So instead of turning
   the vertices, the bone gets a child `<bone>_Bind` with local rotation D and no translation, and the bone's entry in the
   rigid matrix list (and the skin bone lists of the shapes drawn with it) point at that child. The child is not one of
   Link's bones, so no animation writes it; it holds the mesh where it was. Same result as turning the vertices by D,
   with the mesh data byte for byte.
Flags: bits 26 (rotation zero) and 27 (translation zero) of every bone touched are set from its new values.

Only struct and math; _append_bones uses char_model's own _rlt, _relocated and dict_nodes (imported when first needed).
"""
import math
import struct

BONE = 0x58                 # a BFRES v10 bone (char_model.BONE)
GROW_ALIGN = 0x10000        # the file grows by a multiple of this (char_model.GROW_ALIGN)
F_ROT_ZERO, F_TRANS_ZERO = 1 << 26, 1 << 27
ROOTS = ('Face_Root',)      # the subtrees the rule covers; None = every bone she shares with Link (see NOTES.md, Scope)
TOL = 1e-3                  # radians; her files carry float noise up to 1.8e-4 against Link's (Zelda's eyelids)
SUFFIX = '_Bind'


# ---- rotations: Euler XYZ as the files store it, R = Rz x Ry x Rx (checked against the inverse bind matrices)
def rot_matrix(rx, ry, rz):
    cx, sx, cy, sy, cz, sz = math.cos(rx), math.sin(rx), math.cos(ry), math.sin(ry), math.cos(rz), math.sin(rz)
    return [[cy * cz, sx * sy * cz - cx * sz, cx * sy * cz + sx * sz],
            [cy * sz, sx * sy * sz + cx * cz, cx * sy * sz - sx * cz],
            [-sy, sx * cy, cx * cy]]


def rot_euler(m):
    """The Euler XYZ angles of a rotation matrix (the inverse of rot_matrix)."""
    if abs(m[2][0]) < 1 - 1e-12:
        return math.atan2(m[2][1], m[2][2]), -math.asin(m[2][0]), math.atan2(m[1][0], m[0][0])
    if m[2][0] < 0:                                   # ry = +pi/2: only rx - rz is defined; rz = 0
        return math.atan2(m[0][1], m[0][2]), math.pi / 2, 0.0
    return math.atan2(-m[0][1], -m[0][2]), -math.pi / 2, 0.0


def _mul(a, b):
    return [[sum(a[i][k] * b[k][j] for k in range(3)) for j in range(3)] for i in range(3)]


def _tr(a):
    return [[a[j][i] for j in range(3)] for i in range(3)]


def _vec(a, v):
    return [a[i][0] * v[0] + a[i][1] * v[1] + a[i][2] * v[2] for i in range(3)]


def rot_angle(a, b):
    """The angle between two rotations, radians."""
    t = sum(a[i][k] * b[i][k] for i in range(3) for k in range(3))
    return math.acos(max(-1.0, min(1.0, (t - 1) / 2)))


# ---- the skeleton and the shapes in the body
def _str(d, off):
    n = struct.unpack_from('<H', d, off)[0]
    return bytes(d[off + 2:off + 2 + n]).decode()


def _skel(d):
    model = struct.unpack_from('<Q', d, 0x28)[0]
    assert d[model:model + 4] == b'FMDL'
    skel = struct.unpack_from('<Q', d, model + 0x18)[0]
    assert d[skel:skel + 4] == b'FSKL'
    flags = struct.unpack_from('<I', d, skel + 4)[0]
    bdict, bvals, m2b, inv = struct.unpack_from('<4Q', d, skel + 8)
    nb, ns, nr = struct.unpack_from('<3H', d, skel + 0x38)
    names = [_str(d, struct.unpack_from('<Q', d, bvals + BONE * i)[0]) for i in range(nb)]
    return {'model': model, 'skel': skel, 'flags': flags, 'dict': bdict, 'bones': bvals, 'm2b': m2b, 'inv': inv,
            'nb': nb, 'ns': ns, 'nr': nr, 'names': names}


def _shapes(d, model):
    """[(FSHP offset, bone index, vertex skin count, skin bone list offset, its length)]"""
    vals = struct.unpack_from('<Q', d, model + 0x28)[0]
    out = []
    for i in range(struct.unpack_from('<H', d, model + 0x6a)[0]):
        o = vals + 0x60 * i
        assert d[o:o + 4] == b'FSHP'
        out.append((o, struct.unpack_from('<H', d, o + 0x54)[0], d[o + 0x5a], struct.unpack_from('<Q', d, o + 0x20)[0],
                    struct.unpack_from('<H', d, o + 0x58)[0]))
    return out


def _set_zero_flags(d, o):
    """Bits 26/27 of the bone at o from its rotation and translation; values within 1e-7 of zero are written as zero."""
    rot = list(struct.unpack_from('<3f', d, o + 0x3c))
    pos = list(struct.unpack_from('<3f', d, o + 0x4c))
    fl = struct.unpack_from('<I', d, o + 0x2c)[0] & ~(F_ROT_ZERO | F_TRANS_ZERO)
    if all(abs(x) < 1e-7 for x in rot):
        struct.pack_into('<3f', d, o + 0x3c, 0.0, 0.0, 0.0)
        fl |= F_ROT_ZERO
    if all(abs(x) < 1e-7 for x in pos):
        struct.pack_into('<3f', d, o + 0x4c, 0.0, 0.0, 0.0)
        fl |= F_TRANS_ZERO
    struct.pack_into('<I', d, o + 0x2c, fl)


def fix_bind_rotations(body, link_body, roots=ROOTS, tol=TOL):
    """body with the rule of this module's header applied; (new body, changes). changes: one dict per bone, `bone`, `old`
    and `new` (Euler XYZ), `angle` (radians), `d` (D, 3x3), `smooth`/`rigid` (matrix list entries or -1), `children` (names), `helper`
    (the new child's name, rigid only), `shapes` (FSHP indices re-pointed), or `bone` and `skipped` (the reason) for a
    bone the rule cannot take. With no bone to change the body comes back as it was, the same bytes."""
    d = bytearray(body)
    s = _skel(d)
    ls = _skel(link_body)
    if (s['flags'] >> 12) & 7 != 1 or (ls['flags'] >> 12) & 7 != 1:
        raise ValueError('a skeleton whose rotations are not Euler XYZ')
    names, bv, nb = s['names'], s['bones'], s['nb']
    lat = {n: ls['bones'] + BONE * i for i, n in enumerate(ls['names'])}
    parent = [struct.unpack_from('<h', d, bv + BONE * i + 0x22)[0] for i in range(nb)]
    if any(p >= i for i, p in enumerate(parent)):
        raise ValueError('a bone before its parent')
    kids = [[] for _ in range(nb)]
    for i, p in enumerate(parent):
        if p >= 0:
            kids[p].append(i)
    scope = [roots is None or names[i] in roots for i in range(nb)]
    for i in range(nb):                                  # parents first: a bone under a root is in
        if not scope[i] and parent[i] >= 0 and scope[parent[i]]:
            scope[i] = True
    shapes = _shapes(d, s['model'])
    changes, helpers = [], []
    for i in range(nb):
        n = names[i]
        if not scope[i] or n not in lat:
            continue
        o = bv + BONE * i
        old = struct.unpack_from('<3f', d, o + 0x3c)
        new = struct.unpack_from('<3f', link_body, lat[n] + 0x3c)
        r_old, r_new = rot_matrix(*old), rot_matrix(*new)
        angle = rot_angle(r_old, r_new)
        if angle <= tol:
            continue
        sc = struct.unpack_from('<3f', d, o + 0x30) + struct.unpack_from('<3f', link_body, lat[n] + 0x30)
        fl = struct.unpack_from('<I', d, o + 0x2c)[0]
        why = ('scaled' if any(abs(x - 1) > 1e-6 for x in sc) else
               'cumulative transform flags' if fl >> 28 or any(struct.unpack_from('<I', d, bv + BONE * j + 0x2c)[0] >> 28
                                                               for j in kids[i]) else
               'a billboard' if (fl >> 16) & 7 else None)
        if why:
            changes.append({'bone': n, 'skipped': why, 'angle': angle})
            continue
        dm = _mul(_tr(r_new), r_old)                     # D: what the bone's frame lost, handed to what hangs on it
        d[o + 0x3c:o + 0x4c] = link_body[lat[n] + 0x3c:lat[n] + 0x4c]
        _set_zero_flags(d, o)
        for j in kids[i]:
            oc = bv + BONE * j
            t = _vec(dm, struct.unpack_from('<3f', d, oc + 0x4c))
            e = rot_euler(_mul(dm, rot_matrix(*struct.unpack_from('<3f', d, oc + 0x3c))))
            struct.pack_into('<3f', d, oc + 0x3c, *e)
            struct.pack_into('<3f', d, oc + 0x4c, *t)
            _set_zero_flags(d, oc)
        smooth, rigid = struct.unpack_from('<hh', d, o + 0x24)
        if smooth >= 0:
            if smooth >= s['ns'] or struct.unpack_from('<H', d, s['m2b'] + 2 * smooth)[0] != i:
                raise ValueError(f'{n}: smooth index {smooth} is not its entry in the matrix list')
            io = s['inv'] + 48 * smooth
            m = struct.unpack_from('<12f', d, io)
            rows = [m[0:4], m[4:8], m[8:12]]
            out = [sum(dm[r][k] * rows[k][c] for k in range(3)) for r in range(3) for c in range(4)]
            struct.pack_into('<12f', d, io, *out)
        # shapes drawn in the bone's own frame: through its rigid entry (skin count 1), or directly (skin count 0)
        direct = [k for k, (so, bone, skin, _, _) in enumerate(shapes) if skin == 0 and bone == i]
        ch = {'bone': n, 'old': tuple(old), 'new': tuple(new), 'angle': angle, 'd': dm, 'smooth': smooth, 'rigid': rigid,
              'children': [names[j] for j in kids[i]], 'helper': None, 'shapes': []}
        if rigid >= 0 or direct:
            if rigid >= 0 and (rigid < s['ns'] or rigid >= s['ns'] + s['nr'] or
                               struct.unpack_from('<H', d, s['m2b'] + 2 * rigid)[0] != i):
                raise ValueError(f'{n}: rigid index {rigid} is not its entry in the matrix list')
            helpers.append((i, dm, rigid, ch))
        changes.append(ch)
    if not helpers:
        return (bytes(d) if changes else body), changes
    # the helper bones: appended, then the rigid entries and the shapes pointed at them
    taken = set(names)
    recs = []
    for k, (i, dm, rigid, ch) in enumerate(helpers):
        o = bv + BONE * i
        name = names[i] + SUFFIX
        while name in taken:
            name += '_'
        taken.add(name)
        rec = bytearray(d[o:o + BONE])
        struct.pack_into('<QQQ', rec, 8, 0, 0, 0)                       # no user data
        struct.pack_into('<HhhhHH', rec, 0x20, nb + k, i, -1, rigid, 0, 0)   # index, parent, smooth, rigid, billboard, user data
        struct.pack_into('<3f', rec, 0x30, 1.0, 1.0, 1.0)
        struct.pack_into('<4f', rec, 0x3c, *rot_euler(dm), 1.0)
        struct.pack_into('<3f', rec, 0x4c, 0.0, 0.0, 0.0)
        _set_zero_flags(rec, 0)
        recs.append((name, bytes(rec)))
        ch['helper'] = name
        if rigid >= 0:
            struct.pack_into('<h', d, o + 0x26, -1)
            struct.pack_into('<H', d, s['m2b'] + 2 * rigid, nb + k)
        for q, (so, bone, skin, lo, ln) in enumerate(shapes):
            if skin > 1:
                continue                                   # smooth shapes go through the inverse bind matrix (3.)
            hit = False
            if skin == 0 and bone == i:
                struct.pack_into('<H', d, so + 0x54, nb + k)
                hit = True
            for e in range(ln):
                if struct.unpack_from('<H', d, lo + 2 * e)[0] == i:
                    struct.pack_into('<H', d, lo + 2 * e, nb + k)
                    hit = True
            if hit:
                ch['shapes'].append(q)
    return _append_bones(d, recs), changes


def _append_bones(d, recs):
    """d (bytearray) with the bone records recs [(name, 0x58 bytes with the name pointer still to set)] appended to its
    skeleton: a new bone array, name dictionary and the new names. They go into the zero padding extend_skeleton left
    between the name dictionary and the relocation table when that is where the dictionary ends and they fit (the file keeps
    its size); otherwise before the relocation table, the file growing by a multiple of GROW_ALIGN, as extend_skeleton
    does. The old array and dictionary stay behind unused."""
    import char_model as cm   # _rlt, _relocated, dict_nodes: char_model's own (this module is meant to live next to it)
    s = _skel(d)
    skel, bdict, bvals, nb, names = s['skel'], s['dict'], s['bones'], s['nb'], s['names']
    rlt, secs, ents, rlt_end = cm._rlt(d)
    if rlt_end != struct.unpack_from('<I', d, 0x1c)[0] or rlt_end != len(d):
        raise ValueError('the relocation table does not end the body')
    reloc = cm._relocated(ents)
    rset = set(reloc)
    bone_rel = sorted({(p - bvals) % BONE for p in rset if bvals <= p < bvals + BONE * nb})
    cnt = struct.unpack_from('<i', d, bdict + 4)[0]
    assert cnt == nb
    node_rel = sorted({(p - bdict - 8) % 16 for p in rset if bdict + 8 <= p < bdict + 8 + 16 * (cnt + 1)})
    root_key_rel = (bdict + 16) in rset
    dict_end = bdict + 8 + 16 * (cnt + 1)
    free = (dict_end + 7) & ~7
    padded = free <= rlt and not any(d[free:rlt])        # the dictionary is the last thing before the table
    all_names = names + [n for n, _ in recs]

    def build(at):
        blob = bytearray()

        def align(a):
            while len(blob) % a:
                blob.append(0)
        name_off = {}
        for n, _ in recs:
            align(8)
            name_off[n] = at + len(blob)
            nm = n.encode()
            blob.extend(struct.pack('<H', len(nm)) + nm + b'\0')
        align(8)
        arr = at + len(blob)
        blob.extend(d[bvals:bvals + BONE * nb])
        for n, rec in recs:
            rec = bytearray(rec)
            struct.pack_into('<Q', rec, 0, name_off[n])
            blob.extend(rec)
        align(8)
        dic = at + len(blob)
        blob.extend(struct.pack('<Ii', 0, len(all_names)))
        for k, (ref, left, right) in enumerate(cm.dict_nodes(all_names)):
            if k == 0:
                kp = struct.unpack_from('<Q', d, bdict + 16)[0]
            elif k <= nb:
                kp = struct.unpack_from('<Q', d, bvals + BONE * (k - 1))[0]
            else:
                kp = name_off[all_names[k - 1]]
            blob.extend(struct.pack('<IHHQ', ref, left, right, kp))
        align(8)
        slots = [arr + BONE * b + r for b in range(len(all_names)) for r in bone_rel]
        slots += [dic + 8 + 16 * k + r for k in range(len(all_names) + 1) if k or root_key_rel for r in node_rel]
        new_ents = []
        for p in sorted(slots):
            if new_ents and new_ents[-1][0] + 8 * new_ents[-1][2] == p and new_ents[-1][2] < 255:
                new_ents[-1][2] += 1
            else:
                new_ents.append([p, 1, 1, 0])
        return blob, arr, dic, new_ents

    blob, arr, dic, new_ents = build(free) if padded else (None, 0, 0, [])
    if padded and len(blob) + 8 * len(new_ents) <= rlt - free:
        at = free
        new_rlt = rlt - 8 * len(new_ents)                # the table grows downwards into the padding: same file size
        blob.extend(bytes(new_rlt - at - len(blob)))
    else:
        at = rlt
        blob, arr, dic, new_ents = build(at)
        blob.extend(bytes((-(len(blob) + 8 * len(new_ents))) % GROW_ALIGN))
        new_rlt = at + len(blob)
    delta = new_rlt + (rlt_end - rlt) + 8 * len(new_ents) - len(d)
    if delta:
        for p in reloc:                                  # pointers past the old end of the data move with it
            v = struct.unpack_from('<Q', d, p)[0]
            if v >= rlt:
                struct.pack_into('<Q', d, p, v + delta)
    struct.pack_into('<QQ', d, skel + 8, dic, arr)
    struct.pack_into('<H', d, skel + 0x38, len(all_names))
    n0 = secs[0][4]
    ents = ents[:n0] + new_ents + ents[n0:]
    secs[0][2] = new_rlt - secs[0][1]
    for sec in secs[1:]:
        sec[1] += new_rlt - rlt
        sec[3] += len(new_ents)
    secs[0][4] += len(new_ents)
    out = bytearray(d[:at]) + blob
    assert len(out) == new_rlt
    out += b'_RLT' + struct.pack('<II', new_rlt, len(secs)) + bytes(4)
    for sec in secs:
        out += struct.pack('<QIIii', *sec)
    for e in ents:
        out += struct.pack('<IHBB', *e)
    struct.pack_into('<I', out, 0x18, new_rlt)
    struct.pack_into('<I', out, 0x1c, len(out))
    assert (len(out) - len(d)) % GROW_ALIGN == 0
    return bytes(out)
