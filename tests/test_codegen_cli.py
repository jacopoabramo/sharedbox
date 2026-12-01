from __future__ import annotations

import os
import shutil
import subprocess
import sys
import tempfile
from collections.abc import Generator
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
    assert (TESTS / "codegen_types.py").resolve().as_posix() in dependencies.split()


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


def test_cmake_regenerates_after_an_edit(outside_temp: Path) -> None:
    """Generate the header only when the types' module changes, and stop on a broken one."""
    cmake = cmake_or_skip()
    types = outside_temp / "types" / "app_types.py"
    types.parent.mkdir()
    types.write_text(TYPES)
    build = outside_temp / "build"
    subprocess.run(
        [
            cmake,
            "-S",
            str(PROJECT),
            "-B",
            str(build),
            f"-DCMAKE_PREFIX_PATH={Path(sharedbox.get_include()).parent}",
            f"-DPython_EXECUTABLE={sys.executable}",
            f"-DTYPES_DIR={types.parent}",
        ],
        check=True,
        capture_output=True,
    )

    def compile_app() -> subprocess.CompletedProcess[str]:
        return subprocess.run(
            [cmake, "--build", str(build), "--config", "Release"],
            capture_output=True,
            text=True,
            check=False,
        )

    first = compile_app()
    assert first.returncode == 0, first.stdout + first.stderr
    header = build / "sharedbox_generated" / "app_types.h"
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
