"""The co-op line's install steps (TASK-152: moved out of installer/steps.py unchanged; ids, records and keys as before).
They run after the Shapes step (installer/lines/coop/__init__.py STEPS)."""
import shutil

from ...runner import Step
from ...steps import fingerprint, remove, run_tool


class CharModels(Step):
    """profile/characters: the story characters the game itself draws as the player (coop_character; single player and
    co-op), built from this install's RomFS by tools/char_model.py (runtime/char_model.c serves them in place of Link's
    model): each character's model with Link's bones added, renamed for Link's place, its palette map for the co-op
    figure, and Player.pack's retargeting animation setting. Pure Python (the release's 3.14, compression.zstd). Game
    data: they stay in this install. Optional: on a failure every player is drawn as Link (in co-op, the others still
    see the chosen character as a figure)."""
    id = 'char_models'

    def key(self, ctx):
        tools = [ctx.layout.tools / n for n in ('char_model.py', 'bindrot.py', 'link_figure.py', 'bfres.py', 'txtg.py', 'byml_rw.py')]
        return fingerprint('char-models-5', ctx.keys['extract'], *tools)

    def current(self, ctx, record):
        return record.get('skipped') or (ctx.dest / 'profile' / 'characters' / 'characters.txt').is_file()

    def run(self, ctx):
        layout, rep, dest = ctx.layout, ctx.reporter, ctx.dest
        if not (layout.tools / 'char_model.py').is_file():
            # no co-op module (TASK-151: VR alone, or co-op removed again): an earlier co-op build's characters go too
            shutil.rmtree(dest / 'profile' / 'characters', ignore_errors=True)
            return {'skipped': True}
        out = dest / 'profile' / 'characters'
        code, log = run_tool(ctx, 'character-models', layout.tools / 'char_model.py', [dest / 'romfs', out])
        if code:
            rep.log(f'character models: failed (exit {code}, {log}); every player is drawn as Link')
            (out / 'characters.txt').unlink(missing_ok=True)
        return {}


class CoopPeer(Step):
    """mods/CoopPeer: the actors the game draws for the other players in co-op (PROP-010, TASK-096: CoopPeer_link and a
    CoopPeer_<id> per story character the char_models step built; TASK-139: CoopPeer_horse[_<type>], their horses' display
    copies; runtime/coop_peer.inc spawns and poses them), built from
    this install's RomFS by tools/build_coop_peer.py (packs, RSDB ActorInfo/GameActorInfo rows, resource sizes). A plain
    RomFS mod, so the mods menu lists it; it must stay on for co-op (the runtime logs it when a remote player's actor
    can't be made). Pure Python (the release's 3.14). Game data: it stays in this install. Optional: on a failure the
    folder is removed and co-op runs without drawn remote players."""
    id = 'coop_peer'
    TOOLS = ('build_coop_peer.py', 'link_figure.py', 'byml_rw.py', 'txtg.py', 'bfres.py')

    def key(self, ctx):
        chars = ctx.dest / 'profile' / 'characters' / 'characters.txt'
        return fingerprint('coop-peer-2', ctx.keys['extract'], ctx.keys.get('char_models', ''),   # 2: TASK-139's horse copies
                           *(ctx.layout.tools / n for n in self.TOOLS), *([chars] if chars.is_file() else []))

    def current(self, ctx, record):
        packs = ctx.dest / 'mods' / 'CoopPeer' / 'romfs' / 'Pack' / 'Actor'   # TASK-139: the horse copies too
        return record.get('skipped') or ((packs / 'CoopPeer_link.pack.zs').is_file() and (packs / 'CoopPeer_horse.pack.zs').is_file())

    def run(self, ctx):
        layout, rep, dest = ctx.layout, ctx.reporter, ctx.dest
        if not (layout.tools / 'build_coop_peer.py').is_file():
            # no co-op module (TASK-151: VR alone, or co-op removed again): an earlier co-op build's packs go too
            remove(dest / 'mods' / 'CoopPeer')
            return {'skipped': True}
        out, chars = dest / 'mods' / 'CoopPeer', dest / 'profile' / 'characters'
        remove(out)   # a fresh build: no file of an older recipe or game version left behind
        args = [dest / 'romfs', out] + ([chars] if (chars / 'characters.txt').is_file() else [])
        code, log = run_tool(ctx, 'coop-peer', layout.tools / 'build_coop_peer.py', args)
        if code:
            rep.log(f'co-op players: failed (exit {code}, {log}); other players are not drawn in co-op')
            remove(out)
        return {}
