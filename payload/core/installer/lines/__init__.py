"""The code lines in this setup (TASK-152): each one is a package installer/lines/<name>/ that the core finds here and
asks for its parts. A setup without a line's package has none of its steps, options or texts (upstream's setup).

A line package's __init__.py may define (all optional; it imports nothing heavy, the window loads it):

    STEPS            ((step id, the id it follows), ...): where the line's steps go in the step order
    step_classes()   the Step classes of those ids (only steps.all_steps calls it, so the window never loads steps.py)
    SELFTEST_STEPS   step ids of the line in the window's self test sample (gui.SAMPLE_START)
    add_arguments(parser), check_arguments(parser, args)   its command line options (cli.py)
    GUI_OPTIONS      ({'name': CLI option without --, 'text': tick box text id, 'help': its explanation's id,
                       'set_up': dest -> bool, whether the install folder is set up with it}, ...): the form's tick boxes
    ASPECT_SIZES     shape sizes added to screens.ASPECT_SIZES (in runtime/cfg.c SHAPED's order, after upstream's)
    shape_sizes(dest, options)   more sizes the Shapes step writes layouts for (options: the CLI's, or None)
    RETIRED_STEPS    {step id: folder in the install}: what steps of older setups left (steps.remove_retired)

and may hold text/<lang>.json: its window and log texts, merged over installer/text/<lang>.json (texts).
"""
import importlib
import json
from pathlib import Path

HERE = Path(__file__).resolve().parent
_modules = None


def names():
    """The lines in this setup, in name order (the order their parts join in)."""
    return sorted(p.name for p in HERE.iterdir() if (p / '__init__.py').is_file())


def modules():
    global _modules
    if _modules is None:
        _modules = [importlib.import_module(f'{__name__}.{n}') for n in names()]
    return _modules


def collect(attr):
    """attr of every line that has it, in line order."""
    return [getattr(m, attr) for m in modules() if hasattr(m, attr)]


def step_order(base):
    """base (step ids) with every line's STEPS placed after the step each names."""
    order = list(base)
    for places in collect('STEPS'):
        for step, after in places:
            order.insert(order.index(after) + 1, step)
    return order


def step_classes():
    return [c for f in collect('step_classes') for c in f()]


def texts(lang):
    """The lines' texts of a window language (text/<lang>.json in each line), merged."""
    out = {}
    for n in names():
        path = HERE / n / 'text' / f'{lang}.json'
        if path.is_file():
            out.update(json.loads(path.read_text(encoding='utf-8')))
    return out
