"""Write a C and C++ header for box classes and stream item types: `python -m sharedbox.codegen`."""

from __future__ import annotations

import argparse
import importlib
import sys
from collections.abc import Sequence
from pathlib import Path

from ._c import emit
from ._describe import BoxDesc, ItemDesc, describe


def main(argv: Sequence[str] | None = None) -> int:
    """Write the header and, if asked, its depfile; return 0, or exit with status 1 and a message."""
    parser = argparse.ArgumentParser(
        prog="python -m sharedbox.codegen",
        description=__doc__,
    )
    parser.add_argument(
        "types",
        nargs="+",
        metavar="MODULE:ATTR",
        help="a SharedBox subclass or a stream item type, by module and name",
    )
    parser.add_argument(
        "-o", "--output", required=True, type=Path, help="the header to write"
    )
    parser.add_argument(
        "--depfile",
        type=Path,
        help="a Make-style file naming the header and the modules it was made from",
    )
    args = parser.parse_args(argv)
    units: list[BoxDesc | ItemDesc] = []
    modules: list[str] = []
    classes: set[type] = set()
    for argument in args.types:
        module, _, attribute = argument.partition(":")
        if not module or not attribute:
            sys.exit(f"{argument}: expected MODULE:ATTR")
        try:
            obj = getattr(importlib.import_module(module), attribute)
        except Exception as error:
            sys.exit(f"{argument}: {type(error).__name__}: {error}")
        try:
            units.append(describe(obj, attribute, classes))
        except TypeError as error:
            sys.exit(f"{module}:{error}")
        if module not in modules:
            modules.append(module)
    try:
        text = emit(units, args.output.name, ", ".join(modules))
    except ValueError as error:
        sys.exit(str(error))
    args.output.parent.mkdir(parents=True, exist_ok=True)
    try:
        unchanged = args.output.read_text(encoding="utf-8") == text
    except (OSError, UnicodeDecodeError):
        unchanged = False
    if not unchanged:
        # A build tool that runs the generator again must not see a newer header and recompile its users.
        args.output.write_text(text, encoding="utf-8")
    if args.depfile is not None:
        tops = {module.partition(".")[0] for module in modules}
        files = {
            Path(file).resolve().as_posix()
            for name, loaded in list(sys.modules.items())
            if name.partition(".")[0] in tops
            and (file := getattr(loaded, "__file__", None)) is not None
        }
        own = {"sharedbox", *sys.stdlib_module_names}
        files.update(
            Path(file).resolve().as_posix()
            for cls in classes
            if cls.__module__.partition(".")[0] not in own
            and (file := getattr(sys.modules.get(cls.__module__), "__file__", None))
            is not None
        )
        files.update(
            source.resolve().as_posix() for source in Path(__file__).parent.glob("*.py")
        )
        target = args.output.resolve().as_posix()
        args.depfile.write_text(
            f"{escape(target)}: {' '.join(escape(f) for f in sorted(files))}\n",
            encoding="utf-8",
        )
    return 0


def escape(path: str) -> str:
    """Escape the spaces of `path` for a Make-style dependency file."""
    return path.replace(" ", "\\ ")


if __name__ == "__main__":
    sys.exit(main())
