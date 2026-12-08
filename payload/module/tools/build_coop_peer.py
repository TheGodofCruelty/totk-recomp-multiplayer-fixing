"""Co-op (PROP-010, TASK-096): builds the mod `CoopPeer`, the actors the game draws in the world for remote players
(CoopPeer_link, and CoopPeer_<id> for every story character char_model.py built), and (TASK-139) their horses' display copies
(CoopPeer_horse[_<type>], see HORSES). Run by the setup's coop_peer step
(installer/steps.py CoopPeer) from this install's own RomFS; no game files are shipped or committed.

    python3 tools/build_coop_peer.py <romfs dir> <out mod dir> [<profile>/characters]

Findings behind the recipe (proposals/PROP-010.md on the share, docs/notes/actor-figure.md):
- PouchPlayer (the inventory screen's Link: Link's model, animations, cloth, a player-type EquipmentUser, no player
  controller) is created by the pause menu and drawn by its viewer only: spawned in the field it stayed at 0,0,0 with no
  drawn model (Category System).
- Npc_Tulin_Sage spawned in the field is drawn, has a physics object, and is placed by the engine's set-transform.
So CoopPeer_link = PouchPlayer's look (model, animations, AI/AS, equipment, cloth, helper bones) on Tulin-sage's world
body (Category NPC, LOD, physics capsule, effect/sound links). Sage behaviour (AI schedule, perception, attention, voice,
ragdoll, IK, life, targeting) is left out: the actor must never act on its own.

Writes, under <out>/romfs: the packs, RSDB/ActorInfo + GameActorInfo with the new rows in sorted place, and the resource
size table (the recomp merges it with the other mods'). Pure Python 3.14 (compression.zstd, the release's Python), with
the setup tools' helpers (link_figure.py: RomFS, zstd dictionaries, SARC members; byml_rw.py).
"""
import copy
import os
import struct
import sys
import zlib
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import byml_rw as B  # noqa: E402
import link_figure as lf  # noqa: E402

try:
    from compression import zstd as _zstd
except ImportError:   # older Python: main() says so
    _zstd = None


class Rom:
    """This install's RomFS (romfs.bin + index.json), read the way the other setup tools do (link_figure.RomFS)."""

    def __init__(self, root):
        self.rom = lf.RomFS(root)
        self.dicts = lf.zstd_dicts(self.rom)   # dict id -> zstd dictionary

    def index(self):
        return self.rom.idx

    def read(self, path, decompress=False):
        data = self.rom.read(path)
        if data is None:
            raise FileNotFoundError(f'{path} is not in the RomFS')
        return lf.unzstd_file(self.rom, self.dicts, path) if decompress and path.endswith('.zs') else data


romfs = None   # the Rom, set by main()


def frame_dict_id(frame):
    """The dictionary id a zstd frame names (0: none); the layout lf.unzstd_file reads."""
    fhd = frame[4]
    size = (0, 1, 2, 4)[fhd & 3]
    at = 5 + (0 if fhd & 0x20 else 1)
    return int.from_bytes(frame[at:at + size], 'little') if size else 0


def sarc_hash(name, mult=0x65):
    h = 0
    for c in name.encode():
        h = (h * mult + (c - 256 if c >= 128 else c)) & 0xFFFFFFFF
    return h


def sarc_write(files, align=8, data_align=16):
    """{name: bytes} -> a little-endian SARC (hash key 0x65, names in SFNT, members aligned to align)."""
    entries = sorted(files.items(), key=lambda kv: sarc_hash(kv[0]))
    names, nodes = bytearray(), []
    for name, _ in entries:
        nodes.append([sarc_hash(name), 0x01000000 | len(names) // 4])
        names += name.encode() + b'\0'
        while len(names) % 4:
            names.append(0)
    head = 0x14 + 0xC + 16 * len(entries) + 8 + len(names)
    data_off = (head + data_align - 1) & ~(data_align - 1)
    blob = bytearray()
    for node, (_, data) in zip(nodes, entries):
        while len(blob) % align:
            blob.append(0)
        node += [len(blob), len(blob) + len(data)]
        blob += data
    out = bytearray(struct.pack('<4sHHIIHH', b'SARC', 0x14, 0xFEFF, data_off + len(blob), data_off, 0x100, 0))
    out += struct.pack('<4sHHI', b'SFAT', 0xC, len(entries), 0x65)
    for n in nodes:
        out += struct.pack('<IIII', *n)
    out += struct.pack('<4sHH', b'SFNT', 8, 0) + names
    out += bytes(data_off - len(out)) + blob
    return bytes(out)


NAME = 'CoopPeer_link'
BASE = 'Npc_Tulin_Sage'          # the world body
LOOK = 'PouchPlayer'             # the player's look
CS = f'Phive/ControllerSetParam/{NAME}.phive__ControllerSetParam.bgyml'
PHYS = f'Component/Physics/{NAME}.engine__component__PhysicsParam.bgyml'
EQUIP = f'Component/EquipmentUserParam/{NAME}.game__component__EquipmentUserParam.bgyml'
SHOOTER = f'Component/ShooterParam/{NAME}.game__component__ShooterParam.bgyml'
MARGIN = 4096                    # extra bytes on every size entry we add or raise (as build_qol's MARGIN spirit)

# ActorParam components: taken from LOOK, kept from BASE; anything else of BASE's is dropped
FROM_LOOK = ('AIInfoRef', 'ASInfoRef', 'ASRef', 'ActorLogicNodeRef', 'AnimationRef', 'ChemicalRef', 'EquipmentUserRef',
             'EventMemberRef', 'GameLifeConditionRef', 'LifterRef', 'ModelBindRef', 'ModelInfoRef', 'ShooterRef')
# TASK-134 (Fable static read coop/re/task134-hits/report.md): 'SensorHitRef' (Tulin's Default_NoGuardOffset) gives the copy the
# SensorHit component (comps+0x428) whose Tg buffer the game fills when an attack touches its Tgt sensor: a player's arrow hitting
# the copy is then a hit record coop.c sends to that player (friendly fire). No Life/damage component (comps+0x2f8): the records are
# never consumed here, the copy takes no damage and plays no reaction of its own.
FROM_BASE = ('AffiliationRef', 'ELinkRef', 'LODRef', 'PreActorSettingRef', 'SLinkRef', 'SensorHitRef', 'SoundFootStepRef',
             'SoundOcclusionRef', 'SystemSetting', 'WorldInfoRef', 'XLinkRef')
# TASK-134: the Tgt sensor's contact collection; Tulin's FriendlyReceipt mask has no PlayerAttack (Link's arrows and weapons pass
# through an NPC of layer Friendly), the game's NPCReceipt mask has it (PhiveConfig: Object, TgtHitAll, PlayerAttack, EnemyAttack,
# AttackAll, ChemicalObject, CustomReceiver, ForbidAutoPlacementArea). The sensor layer stays Friendly (not Player).
RECEIPT = 'Phive/ContactCollectionSensorParam/CoopPeerReceipt.phive__ContactCollectionSensorParam.bgyml'


def pack_of(name):
    return lf.sarc_members(romfs.read(f'Pack/Actor/{name}.pack.zs', True))


def compress_like(path, data):
    """zstd the way the game's original at path is: with the dictionary (and its id in the frame) the original names, or
    none. A frame made with a dictionary but without its id does not load in the game."""
    did = frame_dict_id(romfs.read(path))
    opts = {_zstd.CompressionParameter.compression_level: 19, _zstd.CompressionParameter.content_size_flag: 1}
    if did:
        opts[_zstd.CompressionParameter.dict_id_flag] = 1
    frame = _zstd.ZstdCompressor(options=opts, zstd_dict=romfs.dicts[did] if did else None).compress(
        data, mode=_zstd.ZstdCompressor.FLUSH_FRAME)
    assert frame_dict_id(frame) == did, (path, did)
    return frame


def latest(prefix):
    return max((q for q in romfs.index() if q.startswith(prefix)),
               key=lambda q: int(next(x for x in q.split('.') if x.isdigit())))


def build_pack(name=NAME, cid=None, chars_dir=None):
    """The copy actor's pack; cid: a story character's (PROP-010 characters, 2026-11-29): her model project
    CoopPeer_<cid> (Model/CoopPeer_<cid>.Link_RaulSkin.bfres.mc = the profile's characters/<cid>.bfres.mc, her model with Link's
    bones appended, built by char_model.py) and the retargeting AnimationParam char_model.py builds (her bone lengths kept)."""
    base, look = pack_of(BASE), pack_of(LOOK)
    files = dict(base)
    files.update(look)                       # LOOK's members (distinct names; LOOK wins on the few shared ones)
    ap_base = B.read(base[f'Actor/{BASE}.engine__actor__ActorParam.bgyml'])
    ap_look = B.read(look[f'Actor/{LOOK}.engine__actor__ActorParam.bgyml'])
    comps = {k: ap_look['Components'][k] for k in FROM_LOOK if k in ap_look['Components']}
    comps.update({k: ap_base['Components'][k] for k in FROM_BASE if k in ap_base['Components']})
    comps['PhysicsRef'] = '?' + PHYS
    # LOD: PouchPlayer's (DisableForbidPushJob_NoCalcSkip: EnableCalcSkip False, as Player's), not Tulin's RescueHigh_Sage, whose
    # calc skip slowed the copy past ~20 m and froze it once it left the 6-actor rescue list (pair runs cp2/cp3 2026-11-29,
    # Fable's static read: [actor+0x3fc] bit 0 = skip, from the LOD component [[actor+0x228]+0xb0])
    comps['LODRef'] = ap_look['Components']['LODRef']
    # equipment drawn by the pieces themselves, as an NPC's (Npc_Tulin_Sage: IsDrawByUser false); the player's default leaves
    # the drawing to the player's own code, which this actor has not: pieces were held, active and 'visible' but never drawn
    comps['EquipmentUserRef'] = '?' + EQUIP
    files[EQUIP] = B.write({'$parent': 'Work/Component/EquipmentUserParam/PouchPlayer.game__component__EquipmentUserParam.gyml',
                            'IsDrawByUser': False})
    # TASK-134 (Fable, coop/re/task134-figure-bow): PouchPlayer's ShooterParam puts its arrows in the UI model scene
    # (ChangeToUIModelScene: the arrow on the figure's string was never drawn in the world) and has one arrow, no reserve.
    # Ours: Player's NormalArrow entry (reserve while shooting, as Link's) with 8 arrows, world scene (the flag left out).
    comps['ShooterRef'] = '?' + SHOOTER
    files[SHOOTER] = B.write({'IsDeleteShootableActorsOnDelete': True, 'ShootableActorSettings': [{
        'Actor': 'Work/Actor/NormalArrow.engine__actor__ActorParam.gyml', 'CreateMethod': 'OnInitialization',
        'CreateNumOnInitialization': 1, 'CreatePriority': 'High', 'IsAttachInitAllCreate': False, 'IsMakeReserveActor': True,
        'IsMakeReserveActorShooting': True, 'IsWaitCreationChangeReadyState': True, 'KeyHash': 0, 'MaxActors': 8,
        'ParamNum': 12}]})
    ap = {'Category': 'NPC', 'Components': dict(sorted(comps.items()))}
    for k in list(files):                    # one ActorParam: ours
        if k.startswith('Actor/'):
            del files[k]
    if cid:
        mi = f'Component/ModelInfo/{name}.engine__component__ModelInfo.bgyml'
        files[mi] = B.write({'FmdbName': 'Link_RaulSkin', 'ModelProjectName': name, 'ModelVariationAnims': []})
        ap['Components']['ModelInfoRef'] = '?' + mi
        if chars_dir:   # a story character: the retargeting AnimationParam (her bone lengths kept); Link keeps his own
            an = f'Component/AnimationParam/{name}.engine__component__AnimationParam.bgyml'
            files[an] = (Path(chars_dir) / 'Player.AnimationParam.bgyml').read_bytes()
            ap['Components']['AnimationRef'] = '?' + an
        ap['Components'] = dict(sorted(ap['Components'].items()))
    files[f'Actor/{name}.engine__actor__ActorParam.bgyml'] = B.write(ap)
    # physics: BASE's capsule/character controller, LOOK's cloth and helper bones, no ragdoll/IK/eyes (Rito bones)
    phys = B.read(base[f'Component/Physics/Npc_Rito_Moto_Young.engine__component__PhysicsParam.bgyml'])
    phys['ControllerSetPath'] = 'Work/' + CS[:-len('.bgyml')] + '.gyml'
    files[PHYS] = B.write(phys)
    cs = B.read(base['Phive/ControllerSetParam/Npc_Rito_Moto_Young.phive__ControllerSetParam.bgyml'])
    lk = B.read(look['Phive/ControllerSetParam/PauseMenuPlayer.phive__ControllerSetParam.bgyml'])
    for k in ('Cloth', 'ClothList', 'ClothReaction', 'HelperBoneList'):
        cs[k] = copy.deepcopy(lk[k])
    for k in ('EyeTextureScrollNamePathAry', 'LookIKControllerNamePathAry', 'LookingControllerNamePathAry',
              'RagdollReaction', 'RagdollStructure'):
        cs[k] = []
    # TASK-174 (Saito 2026-12-06: since the figures became real actors the host can't lift a guest standing on a thing: it moves every
    # way but up). The capsule's matter body (layer Friendly, 60 kg) is put where its player's game last had them every frame, so in
    # this game it is an immovable weight on what it stands on; that player only rises once this game's copy rose. COOP_PEER_BODY_LAYER
    # puts that body on another layer; NoHit (the default): things pass through the figure, as before PROP-010,
    # and a lifted platform rises under it.
    # Saito's pair test 2026-12-06 (NoHit): the lift works, riding together fine: NoHit is the default now ('' = Tulin's Friendly).
    layer = os.environ.get('COOP_PEER_BODY_LAYER', 'NoHit')
    if layer:
        mrb = cs['MatterRigidBodyNamePathAry'][0]
        my_mrb = f'Phive/CharacterMatterRigidBodyParam/{name}.phive__CharacterMatterRigidBodyParam.bgyml'
        files[my_mrb] = B.write({'$parent': mrb['FilePath'], 'LayerEntity': layer})
        cs['MatterRigidBodyNamePathAry'] = [dict(mrb, FilePath='Work/' + my_mrb[:-len('.bgyml')] + '.gyml')]
    files[RECEIPT] = B.write({'LayerHitMask': 'NPCReceipt', 'SortTypePoint': 'DistanceFromOtherLastPosition'})
    tgt = [e for e in cs.get('CColSensorNamePathAry', []) if e.get('Name') == 'Tgt']
    assert len(tgt) == 1, 'the world body has no single Tgt contact collection'
    tgt[0]['FilePath'] = 'Work/' + RECEIPT[:-len('.bgyml')] + '.gyml'
    files[CS] = B.write(cs)
    return files


# TASK-139 (Saito 2026-12-02): the other players' horses as display copies, CoopPeer_horse[_<type>], one per horse model family on
# Horse_Link's 47-bone rig. Base: the game's own display horse for that family (HorseGlobalParam.MannequinActorActorNames: placed in
# the field, Category System, drawn; horse component, EquipmentUser and model, but no Ridable, attention, life, perception, target,
# death or brain, and no body rigid body; coop/re/task139-horse/report.md section 5). We drop on top: the hit/target sensors (arrows
# and blades pass through), chemistry, condition, navmesh, affiliation, footstep sounds and event membership; PouchPlayer's LOD (no
# calc skip, as the figures); the figures' capsule body and Category NPC (see build_horse_pack). The look comes from the spawn's blackboard (the owned-horse spawn's keys), the pose from the network.
HORSES = {'CoopPeer_horse': 'Animal_Horse_A', 'CoopPeer_horse_00L': 'Animal_Horse_A_00L', 'CoopPeer_horse_01L': 'Animal_Horse_A_01L',
          'CoopPeer_horse_Epona': 'Animal_Horse_A_Epona', 'CoopPeer_horse_Gold': 'Animal_Horse_A_Gold',
          'CoopPeer_horse_SpPattern': 'Animal_Horse_A_SpPattern', 'CoopPeer_horse_Zelda': 'Animal_Horse_A_Zelda'}
# The display horse's AI (NoMoveAnimal) is KEPT (run t139 h: without it no animation is ever played, so the model never gets its
# animation unit [[M+0x40]+0xe8] and has no skeleton locals to pose): on Enter it puts the horse on the ground once
# (ExecuteActorForceSetPos; our set-transform takes over from the next frame), then loops AS Wait; its interrupts (hit, chemistry,
# dislike) need the sensors / components dropped here. The pose hook overwrites the bones each frame before the world matrices.
HORSE_DROP = ('SensorHitRef', 'ChemicalRef', 'ConditionRef', 'NavMeshObjectRef', 'AffiliationRef', 'SoundFootStepRef', 'EventMemberRef')
HORSE_NO_SENSORS = ('CColSensorNamePathAry', 'ControllerSensorNamePathAry', 'RigidBodySensorNamePathAry', 'ShapeNamePathAry')


def member_of(ref):
    """A param path as ActorParam/$parent name it ('?Component/X.bgyml', 'Work/Actor/X.gyml') -> the pack member name."""
    ref = ref.lstrip('?')
    if ref.startswith('Work/'):
        ref = ref[5:]
    return ref[:-5] + '.bgyml' if ref.endswith('.gyml') else ref


def effective(files, path, key):
    """A component ref through the $parent chain of the ActorParam at path (the first that names it)."""
    while path in files:
        ap = B.read(files[path])
        if key in ap.get('Components', {}):
            return ap['Components'][key]
        if '$parent' not in ap:
            return None
        path = member_of(ap['$parent'])
    return None


def build_horse_pack(name, src):
    base = pack_of(BASE)
    files = {k: d for k, d in base.items() if not k.startswith('Actor/')}   # the figures' world body's files (not its ActorParam)
    files.update(pack_of(src))
    look = pack_of(LOOK)
    src_ap = f'Actor/{src}.engine__actor__ActorParam.bgyml'
    comps = {k: '' for k in HORSE_DROP}
    lod = B.read(look[f'Actor/{LOOK}.engine__actor__ActorParam.bgyml'])['Components']['LODRef']
    comps['LODRef'] = lod
    for k, d in look.items():   # PouchPlayer's LOD param (and its parents) with it
        if k.startswith('Component/LODParam/') and k not in files:
            files[k] = d
    # physics (run t139 e, 2026-12-02: the display horse's own physics has no body, so set-transform had nothing to move and the copy
    # stood still): the figures' world body (BASE's capsule character controller, which set-transform drives; NoHit layer in the row)
    # with the horse's cloth (mane, tail) and helper bones, without target sensors, ragdoll, eyes or look IK
    hcs = B.read(files[member_of(B.read(files[member_of(effective(files, src_ap, 'PhysicsRef'))])['ControllerSetPath'])])
    phys = B.read(base['Component/Physics/Npc_Rito_Moto_Young.engine__component__PhysicsParam.bgyml'])
    cs = B.read(base['Phive/ControllerSetParam/Npc_Rito_Moto_Young.phive__ControllerSetParam.bgyml'])
    for k in ('Cloth', 'ClothList', 'ClothReaction', 'ClothReactionDefault', 'HelperBoneList'):
        if k in hcs:
            cs[k] = copy.deepcopy(hcs[k])
    for k in HORSE_NO_SENSORS[:3] + ('EyeTextureScrollNamePathAry', 'LookIKControllerNamePathAry', 'LookingControllerNamePathAry',
                                     'RagdollReaction', 'RagdollStructure'):
        cs[k] = []
    my_cs = f'Phive/ControllerSetParam/{name}.phive__ControllerSetParam.bgyml'
    my_phys = f'Component/Physics/{name}.engine__component__PhysicsParam.bgyml'
    files[my_cs] = B.write(cs)
    phys['ControllerSetPath'] = 'Work/' + my_cs[:-len('.bgyml')] + '.gyml'
    files[my_phys] = B.write(phys)
    comps['PhysicsRef'] = '?' + my_phys
    files[f'Actor/{name}.engine__actor__ActorParam.bgyml'] = B.write(   # Category NPC as the figures (the display horse's System: static)
        {'$parent': 'Work/' + src_ap[:-len('.bgyml')] + '.gyml', 'Category': 'NPC', 'Components': dict(sorted(comps.items()))})
    return files


def rsdb_rows(names=((NAME, None),)):
    out = {}
    for tab in ('ActorInfo', 'GameActorInfo'):
        path = latest(f'RSDB/{tab}.Product.')
        rows = B.read(romfs.read(path, True))
        by = {r['__RowId']: r for r in rows}
        new_rows = []
        for name, cid in names:
          assert name not in by
          if cid and cid.startswith('horse:'):   # TASK-139: the display horse's row, never deleted by distance, no hit layer
              src = cid[6:]
              row = copy.deepcopy(by[src]) if src in by else {}
              if tab == 'ActorInfo':
                  row.pop('ActorName', None)
                  for k in ('DisplayRadius', 'LoadRadius', 'DisplayDistanceType', 'DeleteRadiusOffset', 'UnloadRadiusOffset'):
                      if k in by['Player']: row[k] = copy.deepcopy(by['Player'][k])
                  for k in ('InstanceHeapSize', 'PreActorRenderInfoHeapSize'):
                      if k in row: row[k] = row[k] * 2
                  row['Category'] = 'NPC'   # as the ActorParam (run t139 e: a System copy stood still)
              else:
                  row.update({'CreatePriority': 'High', 'IsAreaCullingDisable': True, 'MainRigidBodyLayer': 'NoHit'})
              row['__RowId'] = name
              new_rows.append(row)
              continue
          if tab == 'ActorInfo':
              row = copy.deepcopy(by[BASE])
              lk = by[LOOK]
              for k in ('ASInfoAutoPlayMaterials', 'ActorName', 'ModelVariationFmabName', 'IsEventHideCharacter'):
                  row.pop(k, None)
              for k in ('AnimationResources', 'FmdbName', 'ModelProjectName', 'ModelAabbMax', 'ModelAabbMin'):
                  row[k] = copy.deepcopy(lk[k])
              # never deleted by distance: the player's radii (Player: DisplayRadius 100000, LoadRadius 100100; Tulin's 200 + 10 delete
              # offset would let the delete judge 0x634680 mark it outside every centre)
              for k in ('DisplayRadius', 'LoadRadius', 'DisplayDistanceType', 'DeleteRadiusOffset', 'UnloadRadiusOffset'):
                  if k in by['Player']: row[k] = copy.deepcopy(by['Player'][k])
              row['InstanceHeapSize'] = max(by[BASE]['InstanceHeapSize'], lk['InstanceHeapSize']) * 2
              row['PreActorRenderInfoHeapSize'] = max(by[BASE]['PreActorRenderInfoHeapSize'],
                                                      lk['PreActorRenderInfoHeapSize']) * 2
          else:
              row = {'CreatePriority': 'High', 'DefaultAffiliation': by[BASE]['DefaultAffiliation'],
                     'IsAreaCullingDisable': True, 'MainRigidBodyLayer': 'NoHit', 'MaxLife': 100}
          if cid and tab == 'ActorInfo':
              row['ModelProjectName'] = name   # her file, served under this project (FmdbName stays Link_RaulSkin)
          row['__RowId'] = name
          new_rows.append(row)
        rows = sorted(list(rows) + new_rows, key=lambda r: r['__RowId'])
        out[path] = B.write(rows)
    return out


CHAR_SIZES = {}   # model output path -> (her own model's RSTB key, her decoded total, own total) (characters.txt)


def restbl(outputs):
    """The resource size table with entries for our new/grown files (build_qol.restbl_patch's layout)."""
    path = latest('System/Resource/ResourceSizeTable.')
    t = romfs.read(path, True)
    assert t[:6] == b'RESTBL'
    strsize, count, ncount = struct.unpack_from('<III', t, 10)
    crc = {struct.unpack_from('<I', t, 22 + i * 8)[0]: struct.unpack_from('<I', t, 26 + i * 8)[0] for i in range(count)}
    names = t[22 + count * 8:]

    def need(p, size, factor):
        k = zlib.crc32(p.encode())
        crc[k] = max(crc.get(k, 0), (int(size * factor) + MARGIN + 31) & ~31)

    for p, data in outputs.items():
        raw = p[:-3] if p.endswith('.zs') else p
        if p in CHAR_SIZES:   # a character's model (as char_model.c raises Link's: her entry x her total / own total)
            own_key, total, own_total = CHAR_SIZES[p]
            base = crc.get(zlib.crc32(own_key.encode()), 0)
            crc[zlib.crc32(p[:-3].encode())] = (int(base * total / max(own_total, 1) * 1.1) + MARGIN + 31) & ~31
            continue
        if raw.endswith('.pack'):
            need(raw, len(data), 1.5)
            for m, d in lf.sarc_members(data).items():
                if zlib.crc32(m.encode()) not in crc:   # a member no vanilla pack has: ours
                    need(m, 5200 + 4 * len(d), 1)
        else:                                            # the grown RSDB tables: vanilla entry + 3x growth
            k = zlib.crc32(raw.encode())
            van = len(romfs.read(p, True))
            crc[k] = crc.get(k, 0) + 3 * max(0, len(data) - van) + MARGIN
    out = bytearray(t[:6]) + struct.pack('<IIII', struct.unpack_from('<I', t, 6)[0], strsize, len(crc), ncount)
    for k in sorted(crc):
        out += struct.pack('<II', k, crc[k])
    return path, bytes(out + names)


def main(argv):
    global romfs
    if len(argv) not in (3, 4) or _zstd is None:
        sys.exit(__doc__ if len(argv) not in (3, 4) else 'needs Python 3.14 (compression.zstd)')
    romfs = Rom(argv[1])
    out = Path(argv[2]) / 'romfs'
    # CoopPeer_link has its own model project too (hp15: with the host drawn as a character, the local swap served her file for every
    # Model/Link.Link_RaulSkin.bfres.mc open, the remote Link's copy included: no head, her bone order). Link's file as it is.
    link_mp = f'Model/{NAME}.Link_RaulSkin.bfres.mc'
    outputs = {f'Pack/Actor/{NAME}.pack.zs': sarc_write(build_pack(NAME, 'link')), link_mp: romfs.read('Model/Link.Link_RaulSkin.bfres.mc')}
    CHAR_SIZES[link_mp] = ('Model/Link.Link_RaulSkin.bfres', 1, 1)
    names = [(NAME, 'link')]
    if len(argv) == 4:   # <profile>/characters (char_model.py's output): a copy actor per story character built there
        cdir = Path(argv[3])
        for line in (cdir / 'characters.txt').read_text().splitlines():
            f = line.split('\t')
            if len(f) < 4 or not (cdir / f'{f[0]}.bfres.mc').exists():
                continue
            cid, name = f[0], f'CoopPeer_{f[0]}'
            outputs[f'Pack/Actor/{name}.pack.zs'] = sarc_write(build_pack(name, cid, cdir))
            mp = f'Model/{name}.Link_RaulSkin.bfres.mc'
            outputs[mp] = (cdir / f'{cid}.bfres.mc').read_bytes()
            CHAR_SIZES[mp] = (f'Model/{f[2]}.bfres', int(f[1]), int(f[3]))
            names.append((name, cid))
    for hname, src in HORSES.items():   # TASK-139: the horse copies
        outputs[f'Pack/Actor/{hname}.pack.zs'] = sarc_write(build_horse_pack(hname, src))
        names.append((hname, 'horse:' + src))
    outputs.update(rsdb_rows(tuple(names)))
    rpath, rdata = restbl(outputs)
    outputs[rpath] = rdata
    for p, data in outputs.items():
        like = p if p in romfs.index() else f'Pack/Actor/{BASE}.pack.zs'
        f = out / p
        f.parent.mkdir(parents=True, exist_ok=True)
        f.write_bytes(compress_like(like, data) if p.endswith('.zs') else data)
        print(f'{p}: {len(data)} bytes')


if __name__ == '__main__':
    main(sys.argv)
