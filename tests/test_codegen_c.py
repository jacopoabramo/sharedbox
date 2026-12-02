from __future__ import annotations

import os
import re
import shutil
import subprocess
from collections.abc import Callable, Mapping
from datetime import date
from decimal import Decimal
from pathlib import Path
from typing import Annotated

import numpy as np
import pytest
from codegen_types import (
    Choices,
    Cleaned,
    Either,
    Encoded,
    Grid,
    Labelled,
    Nested,
    Pair,
    Pick,
    Point,
    Scalars,
    Tagged,
    Waves,
)
from hypothesis import example, given
from hypothesis import strategies as st

import sharedbox
from sharedbox import Capacity, SharedBox
from sharedbox.codegen._c import EMITTERS, emit
from sharedbox.codegen._describe import describe

PROJECT = Path(__file__).parent / "cpp" / "codegen"
HEADER = "codegen_types.h"
CODEGEN_NAMES = sorted(
    set(
        re.findall(
            r"\b(?:sbx|SBX)_\w+",
            (Path(sharedbox.get_include()) / "sharedbox" / "codegen.h").read_text(),
        )
    )
)
"""The global names `sharedbox/codegen.h` declares, which no header's namespace may take."""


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
            (Waves, "Waves"),
            (Encoded, "Encoded"),
            (Labelled, "Labelled"),
            (Tagged, "Tagged"),
            (Choices, "Choices"),
            (Pick, "Pick"),
            (Either, "Either"),
        ]
    ]
    return emit(units, HEADER, "codegen_types")


def build(
    headers: str | Mapping[str, str], folder: Path, *targets: str
) -> subprocess.CompletedProcess[str]:
    """Build `targets` of the test project with `headers`, each header's text by its file name.

    A string is the text of `codegen_types.h`.
    """
    if isinstance(headers, str):
        headers = {HEADER: headers}
    cmake = shutil.which("cmake")
    if cmake is None:
        if os.environ.get("SHAREDBOX_REQUIRE_C_CONSUMER"):
            pytest.fail("building the generated header needs cmake")
        pytest.skip("building the generated header needs cmake")
    generated = folder / "generated"
    generated.mkdir(parents=True)
    for name, text in headers.items():
        (generated / name).write_text(text, encoding="utf-8")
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


def test_members_carry_the_encoding_a_reader_needs() -> None:
    """Mark a str member UTF-8 and a date member as a date.toordinal() value, and leave a bytes member bare."""
    text = corpus()
    assert re.search(r"char label\[5\]; /\* UTF-8, at most 5 bytes \*/", text)
    assert re.search(r"char blob\[3\];$", text, re.MULTILINE)
    assert re.search(
        r"int32_t day; /\* offset \d+; ordinal of date\.toordinal\(\) \*/", text
    )


class Dated(SharedBox):
    day: date | None
    when: date | np.int8


def test_a_date_inside_a_choice_carries_its_note() -> None:
    """Put a date's note in the comment of its member inside an optional and a union."""
    text = emit([describe(Dated, "Dated")], "dated_types.h", "dated_types")
    assert "int32_t data; /* offset 4; ordinal of date.toordinal() */" in text
    assert "int32_t date; /* offset 4, date; ordinal of date.toordinal() */" in text


def test_names_are_cleaned() -> None:
    """Suffix a C keyword with an underscore and replace a non-ASCII name by its index."""
    text = emit([describe(Cleaned, "Cleaned")], HEADER, "codegen_types")
    assert re.search(r"int64_t int_;.*\bint\b", text)
    assert re.search(r"double _1;.*größe", text)


def test_a_field_named_typeof_is_cleaned() -> None:
    """Suffix a field named typeof, which GCC and C23 reserve, with an underscore."""
    assert "int64_t typeof_;" in emit([describe(Typeof, "Typeof")], HEADER, "x")


def test_a_header_named_after_a_validate_function_is_refused() -> None:
    """Refuse a header whose C++ namespace would take the name of a validate function."""
    with pytest.raises(
        ValueError, match=r"^point_validate\.h: the C\+\+ namespace point_validate"
    ):
        emit([describe(Point, "Point")], "point_validate.h", "codegen_types")


def test_two_arguments_of_one_struct_name_are_refused() -> None:
    """Refuse two arguments whose structs would both be named motor, naming both."""
    with pytest.raises(
        ValueError,
        match=r"^odr\.h: Motor and Motor both become struct motor; rename one$",
    ):
        emit([describe(MotorA, "Motor"), describe(MotorB, "Motor")], "odr.h", "x")


def test_two_item_types_of_one_layout_get_their_own_struct_and_check() -> None:
    """Give each of two equal item types its own struct and its own check."""
    pt = tuple[np.int8]
    text = emit([describe(pt, "PtA"), describe(pt, "PtB")], HEADER, "codegen_types")
    for name in ("pt_a", "pt_b"):
        assert f"struct {name} {{" in text
        assert re.search(rf"check<(struct )?{name}>\(const sharedbox::stream", text)


def test_a_packed_struct_fails_the_alignment_assert(tmp_path: Path) -> None:
    """Fail the build with "layout changed" when the structs are packed to 1 byte."""
    text = corpus().replace("\nstruct ", "\n#pragma pack(push, 1)\nstruct ", 1)
    result = build(text, tmp_path, "header_c")
    assert result.returncode != 0
    assert "layout changed" in result.stdout + result.stderr


def test_two_headers_with_one_struct_name_link_in_one_program(
    tmp_path: Path, names: Callable[[str], str]
) -> None:
    """Read back what each of two headers' struct motor wrote, linked in either order."""
    headers = {
        "odr_a.h": emit([describe(MotorA, "Motor")], "odr_a.h", "odr_a"),
        "odr_b.h": emit([describe(MotorB, "Motor")], "odr_b.h", "odr_b"),
    }
    built = build(headers, tmp_path, "odr_main", "odr_main_reversed")
    assert built.returncode == 0, built.stdout + built.stderr
    a, b = names("a"), names("b")
    with MotorA.create(a, 0), MotorB.create(b, 0, 0, 0):
        for target in ("odr_main", "odr_main_reversed"):
            program = next(
                tmp_path.rglob(f"{target}.exe" if os.name == "nt" else target)
            )
            result = subprocess.run(
                [program, a, b], capture_output=True, text=True, check=False
            )
            assert (result.returncode, result.stdout.split()) == (
                0,
                ["42", "1", "2", "3"],
            ), target


def test_two_names_for_one_tuple_type_compile_as_cpp(tmp_path: Path) -> None:
    """Compile as C++ a header that names one tuple type with a str member twice."""
    text = emit(
        [describe(Tagged, "Tagged"), describe(Tagged, "Alias")],
        HEADER,
        "codegen_types",
    )
    result = build(text, tmp_path, "header_cpp")
    assert result.returncode == 0, result.stdout + result.stderr


def test_choice_constants_name_positions_bits_and_tags() -> None:
    """Define enum and literal positions, flag bits and union tags, each literal value beside its position."""
    text = corpus()
    for line in [
        "#define CHOICES_COLOR_BLUE 2",
        "#define CHOICES_ACCESS_WRITE UINT64_C(0x4)",
        "#define CHOICES_MODE_FAST 0 /* 'fast' */",
        "#define CHOICES_MODE_3 1 /* 3 */",
        "#define CHOICES_MODE_NONE 2 /* None */",
        "#define CHOICES_MODE__4 4 /* b'x' */",
        "#define CHOICES_MODE_RED 5 /* <Color.RED: 10> */",
        "#define CHOICES_SHAPE_COLOR 1",
        "#define CHOICES_SHAPE_COLOR_GREEN 1",
        "#define CHOICES_PICK_COLOR_RED 0",
    ]:
        assert line in text


def test_choice_structs_assert_their_alignment() -> None:
    """Assert each optional and union struct's alignment, the largest of its members' C alignments."""
    text = corpus()
    for name, alignment in [
        ("choices_maybe", 8),
        ("choices_samples", 1),
        ("choices_word", 4),
        ("choices_note", 4),
        ("choices_shape", 8),
        ("either_value", 8),
    ]:
        assert (
            f"SHAREDBOX_LAYOUT_ASSERT(SHAREDBOX_ALIGNOF(struct {name}) == {alignment});"
            in text
        ), name


def test_a_header_named_after_its_struct_is_refused() -> None:
    """Refuse a header whose C++ namespace would take the name of one of its structs."""
    with pytest.raises(ValueError, match=r"point\.h: the C\+\+ namespace point"):
        emit([describe(Point, "Point")], "point.h", "codegen_types")


@pytest.mark.parametrize("name", ["label", "blob", "tagged_name"])
def test_a_header_named_after_a_view_is_refused(name: str) -> None:
    """Refuse a header whose C++ namespace would take the name of a str or bytes view."""
    with pytest.raises(ValueError, match=rf"^{name}\.h: the C\+\+ namespace {name}"):
        emit([describe(Encoded, "Encoded")], f"{name}.h", "codegen_types")


class MemberClash(SharedBox):
    int: np.int32
    int_: np.int32


class CaseClash(SharedBox):
    v: np.int32
    V: np.int32


class Typeof(SharedBox):
    typeof: int


class Update(SharedBox):
    count: int


class Check(SharedBox):
    count: int


class Read(SharedBox):
    count: int


class Write(SharedBox):
    count: int


class RecordValues(SharedBox):
    count: int


class LengthsFit(SharedBox):
    count: int


class MotorA(SharedBox):
    speed: int


class MotorB(SharedBox):
    a: np.int64
    b: np.int64
    c: np.int64


class LengthClash(SharedBox):
    x: Annotated[str, Capacity(4)]
    x_len: np.int32


class ViewClash(SharedBox):
    label: Labelled
    label_name: Annotated[str, Capacity(5)]


class LengthsFitClash(SharedBox):
    lengths_fit: Annotated[str, Capacity(4)]


class Priced(SharedBox):
    price: Annotated[Decimal, Capacity(10)]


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
        (
            LengthClash,
            (
                r"^LengthClash\.x and LengthClash\.x_len both become the member x_len of"
                r" struct length_clash; rename one$"
            ),
        ),
        (
            LengthsFitClash,
            (
                r"^LengthsFitClash's generated lengths_fit and LengthsFitClash\.lengths_fit"
                r" both become the C\+\+ function lengths_fit of struct lengths_fit_clash;"
                r" rename one$"
            ),
        ),
        (
            ViewClash,
            (
                r"^ViewClash\.label and ViewClash\.label_name both become the C\+\+ function"
                r" label_name of struct view_clash; rename one$"
            ),
        ),
    ],
)
def test_two_names_of_one_c_name_are_refused(
    unit: type[SharedBox], message: str
) -> None:
    """Refuse two fields that become one C member, macro or C++ function, naming both."""
    with pytest.raises(ValueError, match=message):
        emit([describe(unit, unit.__name__)], HEADER, "codegen_types")


def test_check_of_a_type_the_header_lacks_fails_to_compile(tmp_path: Path) -> None:
    """Fail to compile check<int>, which the header does not define."""
    result = build(corpus(), tmp_path, "wrong_type")
    assert result.returncode != 0
    assert re.search(r"wrong_type\.cpp.*delete", result.stdout + result.stderr)


def test_an_unknown_kind_is_refused(monkeypatch: pytest.MonkeyPatch) -> None:
    """Refuse a kind no emitter covers, naming the type and the field."""
    monkeypatch.delitem(EMITTERS, "int")
    with pytest.raises(
        ValueError,
        match=r"^Scalars\.count: int is not supported in a generated header$",
    ):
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
    assert re.search(r"wrong_bool\.cpp.*delete", result.stdout + result.stderr)


def test_a_class_named_update_gets_another_struct_name(tmp_path: Path) -> None:
    """Rename the struct of a class named like a generated function, and build the header."""
    units = [
        describe(cls, cls.__name__)
        for cls in (Update, Check, Read, Write, RecordValues, LengthsFit)
    ]
    text = emit(units, HEADER, "codegen_types")
    for name in ("update", "check", "read", "write", "record_values", "lengths_fit"):
        assert f"struct {name}_2 {{" in text
        assert f"struct {name} {{" not in text
    result = build(text, tmp_path, "header_cpp")
    assert result.returncode == 0, result.stdout + result.stderr


@pytest.mark.parametrize(
    "name",
    [
        "check",
        "read",
        "write",
        "update",
        "record_values",
        "lengths_fit",
        "sharedbox",
        "std",
        *CODEGEN_NAMES,
    ],
)
def test_a_header_named_like_a_name_it_declares_or_uses_is_refused(name: str) -> None:
    """Refuse a header whose C++ namespace would take a generated function's name or a global name."""
    with pytest.raises(
        ValueError, match=rf"^{name}\.h: the C\+\+ namespace {name} would"
    ):
        emit([describe(MotorA, "Settings")], f"{name}.h", "x")


def utf8_samples() -> st.SearchStrategy[list[bytes]]:
    """Byte strings that are mostly invalid UTF-8, valid text, and valid text cut by one byte."""
    return st.lists(
        st.one_of(
            st.binary(max_size=12),
            st.text(max_size=3).map(str.encode),
            st.text(min_size=1, max_size=3).map(lambda text: text.encode()[:-1]),
        ),
        min_size=1,
        max_size=100,
    )


UTF8_EDGES = [
    b"",
    b"\xc0\x80",
    b"\xc1\xbf",
    b"\xe0\x9f\xbf",
    b"\xed\xa0\x80",
    b"\xe2\x82",
    b"\xe2\x82\x28",
    b"\xf0\x8f\xbf\xbf",
    b"\xf4\x90\x80\x80",
    b"\xf5\x80\x80\x80",
    b"\x7f",
    b"\xc2\x80",
    b"\xdf\xbf",
    b"\xe0\xa0\x80",
    b"\xed\x9f\xbf",
    b"\xee\x80\x80",
    b"\xef\xbf\xbf",
    b"\xf0\x90\x80\x80",
    b"\xf4\x8f\xbf\xbf",
]
"""Byte strings at the limits of UTF-8: an overlong form of each length, a surrogate, a cut sequence, a bad continuation byte, a code point above U+10FFFF and a lead byte above F4, which all fail, then the first and last code point of each length, which pass."""


def decodes(sample: bytes) -> bool:
    try:
        sample.decode("utf-8")
    except UnicodeDecodeError:
        return False
    return True


@given(utf8_samples())
@example(UTF8_EDGES)
def test_utf8_check_agrees_with_python(
    corpus_build: tuple[Path, subprocess.CompletedProcess[str]], samples: list[bytes]
) -> None:
    """Accept exactly the byte strings Python decodes as UTF-8, in one run of the C program per example."""
    folder, built = corpus_build
    assert built.returncode == 0, built.stdout + built.stderr
    program = next(folder.rglob("utf8_check.exe" if os.name == "nt" else "utf8_check"))
    result = subprocess.run(
        [program],
        input="".join(f"{sample.hex()}\n" for sample in samples),
        capture_output=True,
        text=True,
        check=True,
    )
    assert result.stdout.split() == [str(int(decodes(s))) for s in samples]


def test_decimal_is_refused() -> None:
    """Refuse a Decimal field, naming the type, the field and the kind."""
    with pytest.raises(
        ValueError,
        match=r"^Priced\.price: decimal is not supported in a generated header$",
    ):
        emit([describe(Priced, "Priced")], HEADER, "codegen_types")


@pytest.mark.parametrize("kind", [str, bytes])
def test_a_bare_str_stream_item_is_refused(kind: type) -> None:
    """Refuse a stream item that is a str or bytes on its own, naming it and pointing to a record."""
    with pytest.raises(
        ValueError,
        match=(
            r"^Name: a str or bytes stream item has no C struct of its size;"
            r" hold it in a record$"
        ),
    ):
        emit([describe(Annotated[kind, Capacity(5)], "Name")], HEADER, "codegen_types")
