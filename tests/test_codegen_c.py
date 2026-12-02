from __future__ import annotations

import os
import re
import shutil
import subprocess
from pathlib import Path

import numpy as np
import pytest
from codegen_types import Cleaned, Grid, Nested, Pair, Point, Scalars

import sharedbox
from sharedbox import SharedBox
from sharedbox.codegen._c import EMITTERS, emit
from sharedbox.codegen._describe import describe

PROJECT = Path(__file__).parent / "cpp" / "codegen"
HEADER = "codegen_types.h"


def corpus() -> str:
    units = [
        describe(obj, name)
        for obj, name in [
            (Scalars, "Scalars"),
            (Grid, "Grid"),
            (Nested, "Nested"),
            (Point, "Point"),
            (Pair, "Pair"),
            (Cleaned, "Cleaned"),
        ]
    ]
    return emit(units, HEADER, "codegen_types")


def build(text: str, folder: Path, *targets: str) -> subprocess.CompletedProcess[str]:
    cmake = shutil.which("cmake")
    if cmake is None:
        if os.environ.get("SHAREDBOX_REQUIRE_C_CONSUMER"):
            pytest.fail("building the generated header needs cmake")
        pytest.skip("building the generated header needs cmake")
    generated = folder / "generated"
    generated.mkdir(parents=True)
    (generated / HEADER).write_text(text, encoding="utf-8")
    prefix = Path(sharedbox.get_include()).parent
    subprocess.run(
        [
            cmake,
            "-S",
            str(PROJECT),
            "-B",
            str(folder / "build"),
            f"-DCMAKE_PREFIX_PATH={prefix}",
            f"-DGENERATED_DIR={generated}",
        ],
        check=True,
        capture_output=True,
    )
    command = [cmake, "--build", str(folder / "build"), "--config", "Release"]
    for target in targets:
        command += ["--target", target]
    return subprocess.run(command, capture_output=True, text=True, check=False)


@pytest.fixture(scope="module")
def corpus_build(
    tmp_path_factory: pytest.TempPathFactory,
) -> tuple[Path, subprocess.CompletedProcess[str]]:
    folder = tmp_path_factory.mktemp("codegen")
    return folder / "build", build(corpus(), folder)


def test_the_header_compiles_with_the_layout_asserts(
    corpus_build: tuple[Path, subprocess.CompletedProcess[str]],
) -> None:
    """Compile the corpus header as C11 and as C++20 with every layout assert."""
    result = corpus_build[1]
    assert result.returncode == 0, result.stdout + result.stderr


def test_a_wrong_offset_fails_the_build(tmp_path: Path) -> None:
    """Fail the build with "layout changed" when one asserted offset is off by one."""
    text, count = re.subn(
        r"offsetof\(struct scalars, flag\) == (\d+)",
        lambda m: f"offsetof(struct scalars, flag) == {int(m[1]) + 1}",
        corpus(),
    )
    assert count == 1
    result = build(text, tmp_path, "header_c")
    assert result.returncode != 0
    assert "layout changed" in result.stdout + result.stderr


def test_names_are_cleaned() -> None:
    """Suffix a C keyword with an underscore and replace a non-ASCII name by its index."""
    text = emit([describe(Cleaned, "Cleaned")], HEADER, "codegen_types")
    assert re.search(r"int64_t int_;.*\bint\b", text)
    assert re.search(r"double _1;.*größe", text)


def test_a_header_named_after_its_struct_is_refused() -> None:
    """Refuse a header whose C++ namespace would take the name of one of its structs."""
    with pytest.raises(ValueError, match=r"point\.h: the C\+\+ namespace point"):
        emit([describe(Point, "Point")], "point.h", "codegen_types")


class MemberClash(SharedBox):
    int: np.int32
    int_: np.int32


class CaseClash(SharedBox):
    v: np.int32
    V: np.int32


@pytest.mark.parametrize(
    ("unit", "message"),
    [
        (
            MemberClash,
            (
                r"^MemberClash\.int and MemberClash\.int_ both become the member int_ of"
                r" struct member_clash; rename one$"
            ),
        ),
        (
            CaseClash,
            (
                r"^CaseClash\.v and CaseClash\.V both become the macro CASE_CLASH_FIELD_V;"
                r" rename one$"
            ),
        ),
    ],
)
def test_two_names_of_one_c_name_are_refused(
    unit: type[SharedBox], message: str
) -> None:
    """Refuse two fields that become one C member or one macro, naming both."""
    with pytest.raises(ValueError, match=message):
        emit([describe(unit, unit.__name__)], HEADER, "codegen_types")


def test_check_of_a_type_the_header_lacks_fails_to_compile(tmp_path: Path) -> None:
    """Fail to compile check<int>, which the header does not define."""
    result = build(corpus(), tmp_path, "wrong_type")
    assert result.returncode != 0
    assert "delete" in result.stdout + result.stderr


def test_an_unknown_kind_is_refused(monkeypatch: pytest.MonkeyPatch) -> None:
    """Refuse a kind no emitter covers, naming the type and the field."""
    monkeypatch.delitem(EMITTERS, "int")
    with pytest.raises(ValueError, match=r"Scalars\.count: int is not supported yet"):
        emit([describe(Scalars, "Scalars")], HEADER, "codegen_types")


def validate_output(
    corpus_build: tuple[Path, subprocess.CompletedProcess[str]],
) -> list[str]:
    folder, built = corpus_build
    assert built.returncode == 0, built.stdout + built.stderr
    program = next(folder.rglob("validate.exe" if os.name == "nt" else "validate"))
    result = subprocess.run([program], capture_output=True, text=True, check=True)
    return result.stdout.split()


def test_validate_names_a_bad_bool(
    corpus_build: tuple[Path, subprocess.CompletedProcess[str]],
) -> None:
    """Return 0 for a zeroed Scalars and the index of its bool field once it holds 2."""
    assert validate_output(corpus_build)[:2] == ["0", "1"]


def test_validate_names_a_bad_bool_array_element(
    corpus_build: tuple[Path, subprocess.CompletedProcess[str]],
) -> None:
    """Return 0 for a zeroed Grid and the index of its bool array once an element holds 2."""
    assert validate_output(corpus_build)[2:] == ["0", "3"]


def test_bools_are_declared_as_sbx_bool() -> None:
    """Declare a bool as sbx_bool and a datetime64 as sbx_datetime64, with no NaT macro."""
    text = corpus()
    assert "sbx_bool flag;" in text
    assert "sbx_bool mask[3];" in text
    assert "sbx_float16 f16;" in text
    assert "sbx_datetime64 stamp;" in text
    assert "_NAT" not in text
    assert "#include <sharedbox/codegen.h>" in text


def test_assigning_an_int_to_a_boolean_fails_to_compile(tmp_path: Path) -> None:
    """Fail to compile a C++ assignment of 7 to a bool member."""
    result = build(corpus(), tmp_path, "wrong_bool")
    assert result.returncode != 0
    assert "delete" in result.stdout + result.stderr
