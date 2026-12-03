from __future__ import annotations

import os
import shutil
import subprocess
import sys
import tempfile
from collections.abc import Callable, Generator
from pathlib import Path

import pytest

import sharedbox

TESTS = Path(__file__).parent
PROJECT = TESTS / "cpp" / "codegen_cmake"
TYPES = """\
from sharedbox import SharedBox


class Settings(SharedBox):
    rate_hz: float
"""
SHAPES = """\
from dataclasses import dataclass


@dataclass(frozen=True)
class Point:
    x: float
    y: float
"""
TYPES_WITH_RECORD = """\
from shapes_pkg.shapes import Point
from sharedbox import SharedBox


class Settings(SharedBox):
    origin: Point
"""


def generate(
    *arguments: str, path: Path = TESTS, cwd: Path | None = None
) -> subprocess.CompletedProcess[str]:
    return subprocess.run(
        [sys.executable, "-m", "sharedbox.codegen", *arguments],
        capture_output=True,
        text=True,
        check=False,
        cwd=cwd,
        env={**os.environ, "PYTHONPATH": str(path)},
    )


def test_the_command_writes_the_header_and_depfile(tmp_path: Path) -> None:
    """Write the header of a box and an item, and a depfile naming the types' module."""
    header = tmp_path / "out.h"
    result = generate(
        "codegen_types:Scalars",
        "codegen_types:Point",
        "-o",
        str(header),
        "--depfile",
        str(tmp_path / "out.h.d"),
    )
    assert result.returncode == 0, result.stderr
    text = header.read_text(encoding="utf-8")
    assert "SCALARS_SCHEMA_HASH" in text
    assert "struct point" in text
    target, _, dependencies = (tmp_path / "out.h.d").read_text().partition(": ")
    assert Path(target) == header
    listed = dependencies.split()
    assert (TESTS / "codegen_types.py").resolve().as_posix() in listed
    codegen = Path(sharedbox.__file__).parent / "codegen"
    assert (codegen / "_c.py").resolve().as_posix() in listed


def test_the_command_leaves_an_unchanged_header_alone(tmp_path: Path) -> None:
    """Keep the header's modification time when the generated text is the same."""
    header = tmp_path / "out.h"
    assert generate("codegen_types:Point", "-o", str(header)).returncode == 0
    os.utime(header, ns=(0, 0))
    result = generate("codegen_types:Point", "-o", str(header))
    assert result.returncode == 0, result.stderr
    assert header.stat().st_mtime_ns == 0


@pytest.mark.parametrize(
    "argument",
    ["codegen_types:missing", "os:path", "broken:Settings", "codegen_types"],
)
def test_the_command_refuses_with_status_1(tmp_path: Path, argument: str) -> None:
    """Exit with status 1 and name the argument that is no box or item type."""
    (tmp_path / "broken.py").write_text("raise RuntimeError('broken on import')\n")
    result = generate(
        argument,
        "-o",
        str(tmp_path / "out.h"),
        path=tmp_path,
        cwd=TESTS,
    )
    assert result.returncode == 1
    assert argument in result.stderr
    assert not (tmp_path / "out.h").exists()


def cmake_or_skip() -> str:
    cmake = shutil.which("cmake")
    if cmake is None:
        if os.environ.get("SHAREDBOX_REQUIRE_C_CONSUMER"):
            pytest.fail("building the generated header needs cmake")
        pytest.skip("building the generated header needs cmake")
    return cmake


@pytest.fixture
def outside_temp() -> Generator[Path, None, None]:
    # MSBuild does not track files under the user's temporary folder, so there it rebuilds every time.
    root = TESTS.parent / "build"
    root.mkdir(exist_ok=True)
    folder = Path(tempfile.mkdtemp(prefix="codegen-cmake-", dir=root))
    yield folder
    shutil.rmtree(folder, ignore_errors=True)


def configure(
    folder: Path, types_dir: Path
) -> Callable[[], subprocess.CompletedProcess[str]]:
    """Configure the test project for the types in `types_dir` and return a function that builds it."""
    cmake = cmake_or_skip()
    build = folder / "build"
    subprocess.run(
        [
            cmake,
            "-S",
            str(PROJECT),
            "-B",
            str(build),
            f"-DCMAKE_PREFIX_PATH={Path(sharedbox.get_include()).parent}",
            f"-DPython_EXECUTABLE={sys.executable}",
            f"-DTYPES_DIR={types_dir}",
        ],
        check=True,
        capture_output=True,
    )
    return lambda: subprocess.run(
        [cmake, "--build", str(build), "--config", "Release"],
        capture_output=True,
        text=True,
        check=False,
    )


def test_cmake_regenerates_after_an_edit(outside_temp: Path) -> None:
    """Generate the header only when the types' module changes, and stop on a broken one."""
    types = outside_temp / "types" / "app_types.py"
    types.parent.mkdir()
    types.write_text(TYPES)
    compile_app = configure(outside_temp, types.parent)
    header = outside_temp / "build" / "sharedbox_generated" / "app_types.h"

    first = compile_app()
    assert first.returncode == 0, first.stdout + first.stderr
    stamp = header.stat().st_mtime_ns
    again = compile_app()
    assert again.returncode == 0, again.stdout + again.stderr
    assert header.stat().st_mtime_ns == stamp

    types.write_text(TYPES + "    count: int\n")
    edited = compile_app()
    assert edited.returncode == 0, edited.stdout + edited.stderr
    assert "SETTINGS_FIELD_COUNT" in header.read_text(encoding="utf-8")

    types.write_text("raise RuntimeError('broken on import')\n")
    broken = compile_app()
    assert broken.returncode != 0
    assert "app_types:Settings" in broken.stdout + broken.stderr


def test_cmake_regenerates_after_editing_another_packages_record(
    outside_temp: Path,
) -> None:
    """Generate the header again when a record's module in another package changes."""
    shapes = outside_temp / "types" / "shapes_pkg" / "shapes.py"
    shapes.parent.mkdir(parents=True)
    (shapes.parent / "__init__.py").write_text("")
    shapes.write_text(SHAPES)
    types = outside_temp / "types" / "app_types.py"
    types.write_text(TYPES_WITH_RECORD)
    compile_app = configure(outside_temp, types.parent)
    header = outside_temp / "build" / "sharedbox_generated" / "app_types.h"

    first = compile_app()
    assert first.returncode == 0, first.stdout + first.stderr
    assert "double y;" in header.read_text(encoding="utf-8")

    shapes.write_text(SHAPES.replace("y: float", "y: int"))
    edited = compile_app()
    assert edited.returncode == 0, edited.stdout + edited.stderr
    assert "int64_t y;" in header.read_text(encoding="utf-8")


BOXES = """\
from sharedbox import SharedBox


class Base(SharedBox):
    rate_hz: float


class Motor(SharedBox):
    speed: int
"""
TYPES_WITH_BOXES = """\
from boxes_pkg.boxes import Base, Motor


class Derived(Base):
    count: int
"""


@pytest.mark.parametrize("argument", ["app_types:Motor", "app_types:Derived"])
def test_the_depfile_names_the_module_of_a_box_and_of_its_base(
    tmp_path: Path, argument: str
) -> None:
    """List the module of a box another package defines, or whose base it defines."""
    boxes = tmp_path / "boxes_pkg" / "boxes.py"
    boxes.parent.mkdir()
    (boxes.parent / "__init__.py").write_text("")
    boxes.write_text(BOXES)
    (tmp_path / "app_types.py").write_text(TYPES_WITH_BOXES)
    result = generate(
        argument,
        "-o",
        str(tmp_path / "out.h"),
        "--depfile",
        str(tmp_path / "out.h.d"),
        path=tmp_path,
        cwd=TESTS,
    )
    assert result.returncode == 0, result.stderr
    _, _, dependencies = (tmp_path / "out.h.d").read_text().partition(": ")
    listed = dependencies.split()
    assert boxes.resolve().as_posix() in listed
    assert not [f for f in listed if f.endswith("/sharedbox/_box.py")]


MODES_BASE = """\
import enum


class Named(enum.Enum):
    def label(self) -> str:
        return self.name.lower()
"""
MODES = """\
import enum

from modes_pkg.base import Named


class Mode(Named):
    IDLE = 1
    RUN = 2


class Bits(enum.Flag):
    A = 1
    B = 2
"""
TYPES_WITH_MODES = """\
from typing import Literal

from modes_pkg.modes import Bits, Mode
from sharedbox import SharedBox


class WithEnum(SharedBox):
    mode: Mode


class WithFlag(SharedBox):
    bits: Bits


class WithLiteral(SharedBox):
    mode: Literal[Mode.IDLE, "other"]
"""


@pytest.mark.parametrize(
    ("argument", "modules"),
    [
        ("app_types:WithEnum", ["modes", "base"]),
        ("app_types:WithFlag", ["modes"]),
        ("app_types:WithLiteral", ["modes", "base"]),
    ],
)
def test_the_depfile_names_the_module_of_an_enum_and_of_its_base(
    tmp_path: Path, argument: str, modules: list[str]
) -> None:
    """List the module of an enum or flag another package defines, of its base, and of an enum in a literal."""
    package = tmp_path / "modes_pkg"
    package.mkdir()
    (package / "__init__.py").write_text("")
    (package / "base.py").write_text(MODES_BASE)
    (package / "modes.py").write_text(MODES)
    (tmp_path / "app_types.py").write_text(TYPES_WITH_MODES)
    result = generate(
        argument,
        "-o",
        str(tmp_path / "out.h"),
        "--depfile",
        str(tmp_path / "out.h.d"),
        path=tmp_path,
        cwd=TESTS,
    )
    assert result.returncode == 0, result.stderr
    _, _, dependencies = (tmp_path / "out.h.d").read_text().partition(": ")
    listed = dependencies.split()
    for module in modules:
        assert (package / f"{module}.py").resolve().as_posix() in listed
    assert not [f for f in listed if f.endswith("/enum.py")]
