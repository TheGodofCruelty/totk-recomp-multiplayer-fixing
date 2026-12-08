"""The co-op line's part of the setup (TASK-152, installer/lines/__init__.py): the CharModels and CoopPeer steps after
Shapes (steps.py here), their texts (text/), and the folder an older setup's step left."""

STEPS = (('char_models', 'shapes'), ('coop_peer', 'char_models'))

# coop_skip (profile/coop-skip): the copies of event flows and SkipSetting components that made every cutscene
# skippable (TASK-069/073/094), removed from the build by TASK-108 (Saito and Josh, 2026-11-30: "only causes issues").
RETIRED_STEPS = {'coop_skip': 'profile/coop-skip'}


def step_classes():
    from .steps import CharModels, CoopPeer
    return [CharModels, CoopPeer]
