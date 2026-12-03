from __future__ import annotations

import enum
import os
import re
import shutil
import subprocess
from collections.abc import Callable, Mapping
from dataclasses import dataclass
from datetime import date
from decimal import Decimal
from pathlib import Path
from typing import Annotated, Literal
from uuid import UUID

import numpy as np
import pytest
from codegen_types import (
    Bag,
    Bin,
    Burst,
    Cased,
    Choices,
    Cleaned,
    Collections,
    Color,
    Either,
    Encoded,
    Grid,
    Labelled,
    Nested,
    Pair,
    Pick,
    Point,
    Reading,
    Scalars,
    Shelf,
    Tagged,
    Tags,
    Track,
    Waves,
)
from hypothesis import example, given
from hypothesis import strategies as st

import sharedbox
from sharedbox import (
    BoundedDict,
    BoundedList,
    Capacity,
    DType,
    MaxShape,
    SharedBox,
    Timed,
)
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
            (Collections, "Collections"),
            (Tags, "Tags"),
            (Shelf, "Shelf"),
            (Bag, "Bag"),
            (Bin, "Bin"),
            (Burst, "Burst"),
            (Track, "Track"),
            (Track, "Replay"),
            (Reading, "Reading"),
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


@dataclass(frozen=True)
class Spaced:
    a: np.int8
    b: np.int32
    c: np.int16


def test_brace_initialisation_follows_the_declared_order(tmp_path: Path) -> None:
    """Fill a struct whose members have gaps between them in the order its class declares them."""
    text = emit([describe(Spaced, "Spaced")], HEADER, "test_codegen_c")
    result = build(text, tmp_path, "brace")
    assert result.returncode == 0, result.stdout + result.stderr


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


def test_two_items_of_one_record_type_get_their_own_struct_and_views() -> None:
    """Give each of two items of one record type with a list its own struct and its own view."""
    text = emit(
        [describe(Track, "Track"), describe(Track, "Replay")], HEADER, "codegen_types"
    )
    for name in ("track", "replay"):
        assert f"struct {name} {{" in text
        assert text.count(f"samples(const struct {name} &value)") == 1


def test_a_list_of_enum_or_literal_defines_its_enum_once() -> None:
    """Define the enum of a list's Enum and of a list's Literal once each, as the items' type."""
    text = emit([describe(ChoiceLists, "ChoiceLists")], HEADER, "codegen_types")
    assert text.count("enum class ") == 2
    assert "    Color items[3]; /* offset 4 */" in text
    assert "    choice_lists_modes_items items[2]; /* offset 4 */" in text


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


def test_choice_constants_name_bits_and_tags() -> None:
    """Define flag bits and union tags as macros, and no macro for the position of an enum or literal."""
    text = corpus()
    for line in [
        "#define CHOICES_ACCESS_WRITE UINT64_C(0x4)",
        "#define CHOICES_SHAPE_COLOR 1",
        "#define CHOICES_OTHER_INT8 2",
    ]:
        assert line in text
    assert "#define CHOICES_COLOR" not in text
    assert "#define CHOICES_MODE" not in text


def test_a_multi_bit_flag_member_has_a_constant_and_counts_in_the_mask(
    corpus_build: tuple[Path, subprocess.CompletedProcess[str]],
) -> None:
    """Define a constant for a flag member of several bits, so validate accepts its bits and refuses another."""
    assert "#define CHOICES_PERMS_ADMIN UINT64_C(0xc)" in corpus()
    assert validate_output(corpus_build, "scalars")[7:] == ["0", "12"]


class Conforming(enum.Flag, boundary=enum.CONFORM):
    A = 1
    B = 4


class Conformed(SharedBox):
    bits: Conforming


def test_a_conform_flag_refuses_undeclared_bits() -> None:
    """Refuse in validate every bit no member declares, whatever the flag's boundary."""
    text = emit([describe(Conformed, "Conformed")], HEADER, "codegen_types")
    assert "(v->bits & ~UINT64_C(0x5)) != 0" in text


class Wide(enum.Flag):
    A = 1
    BIG = (1 << 70) | 1


class Negative(enum.IntFlag):
    A = 1
    ALL = -1


class Overwide(SharedBox):
    bits: Wide


class Underwide(SharedBox):
    bits: Negative


@pytest.mark.parametrize(
    ("unit", "message"),
    [
        (
            Overwide,
            (
                r"^Overwide\.bits: Flag Wide\.BIG has the value 1180591620717411303425,"
                r" outside 0 to 2\*\*64 - 1; a header cannot hold it$"
            ),
        ),
        (
            Underwide,
            (
                r"^Underwide\.bits: Flag Negative\.ALL has the value -1,"
                r" outside 0 to 2\*\*64 - 1; a header cannot hold it$"
            ),
        ),
    ],
)
def test_a_flag_member_outside_64_bits_is_refused(
    unit: type[SharedBox], message: str
) -> None:
    """Refuse a flag member of several bits that is negative or above 2**64 - 1, naming the field and the member."""
    with pytest.raises(ValueError, match=message):
        emit([describe(unit, unit.__name__)], HEADER, "codegen_types")


class Echoing(SharedBox):
    mode: Literal["_1", -5]


def test_literal_fallback_names_do_not_collide() -> None:
    """Number a value that is not an identifier past a value already named like its position."""
    text = emit([describe(Echoing, "Echoing")], HEADER, "codegen_types")
    assert "    _1 = 0, /* '_1' */" in text
    assert "    _1_1 = 1, /* -5 */" in text


def test_an_enum_is_a_native_enum_of_its_positions_defined_once() -> None:
    """Define an enum class once, before its first struct, as an enum class in C++ and a uint16_t in C."""
    text = corpus()
    block = """\
#ifdef __cplusplus
enum class Color : std::uint16_t {
    RED = 0, /* Color.RED = 10 */
    GREEN = 1, /* Color.GREEN = 20 */
    BLUE = 2, /* Color.BLUE = 30 */
};
#else
typedef uint16_t Color;
enum { COLOR_RED = 0, COLOR_GREEN = 1, COLOR_BLUE = 2 };
#endif
"""
    assert text.count(block) == 1
    assert text.count("enum class Color") == 1
    assert text.index(block) < text.index("struct choices {")
    assert "    Color color; /* offset" in text
    assert "    Color data; /* offset" in text


def test_a_literal_is_a_native_enum_named_after_its_field() -> None:
    """Name a literal's enum after its struct and field, its enumerators after its values and note each value."""
    text = corpus()
    block = """\
#ifdef __cplusplus
enum class choices_mode : std::uint16_t {
    fast = 0, /* 'fast' */
    _1 = 1, /* 3 */
    None_ = 2, /* None */
    True_ = 3, /* True */
    _4 = 4, /* b'x' */
    RED = 5, /* <Color.RED: 10> */
};
#else
typedef uint16_t choices_mode;
enum { CHOICES_MODE_FAST = 0, CHOICES_MODE__1 = 1, CHOICES_MODE_NONE = 2, CHOICES_MODE_TRUE = 3, CHOICES_MODE__4 = 4, CHOICES_MODE_RED = 5 };
#endif
"""
    assert block in text
    assert "    choices_mode mode; /* offset" in text


def test_a_mixed_literal_is_accepted() -> None:
    """Accept a Literal of a str, an int, None, a bool, bytes and an enum member, as positions."""
    assert "typedef uint16_t choices_mode;" in corpus()


def test_enumerators_are_cleaned_like_members() -> None:
    """Suffix a keyword with an underscore and number a value that is not an identifier or repeats another."""
    text = emit([describe(Cased, "Cased")], HEADER, "codegen_types")
    for line in [
        "    default_ = 0, /* 'default' */",
        "    _1 = 1, /* 'x y' */",
        "    Fast = 2, /* 'Fast' */",
        "    _3 = 3, /* 'fast' */",
    ]:
        assert line in text


class Sparse(enum.IntEnum):
    LOW = 3
    HIGH = 7


class Counted(enum.IntEnum):
    LOW = enum.auto()
    HIGH = enum.auto()


class Plain(int, enum.Enum):
    LOW = 2
    HIGH = 3


class Zeroed(int, enum.Enum):
    LOW = 0
    HIGH = 1


class Named(enum.StrEnum):
    LOW = "low"
    HIGH = "high"


class Numbered(SharedBox):
    sparse: Sparse


class AutoNumbered(SharedBox):
    counted: Counted


class MixedIn(SharedBox):
    plain: Plain


class Reversed(SharedBox):
    mode: Literal[1, 0]


class Flagged(SharedBox):
    mode: Literal[True, False]


class Skipping(SharedBox):
    mode: Literal[0, 1, 3]


NEEDS = (
    "where the header needs 0, 1; number the members from 0 in order, or declare it as"
    " Enum"
)


@pytest.mark.parametrize(
    ("unit", "message"),
    [
        (Numbered, rf"^Numbered\.sparse: IntEnum Sparse has values 3, 7 {NEEDS}$"),
        (MixedIn, rf"^MixedIn\.plain: IntEnum Plain has values 2, 3 {NEEDS}$"),
        (Reversed, rf"^Reversed\.mode: Literal has values 1, 0 {NEEDS}$"),
        (Flagged, rf"^Flagged\.mode: Literal has values 1, 0 {NEEDS}$"),
        (
            Skipping,
            (
                r"^Skipping\.mode: Literal has values 0, 1, 3 where the header needs"
                r" 0, 1, 2; number the members from 0 in order, or declare it as Enum$"
            ),
        ),
    ],
)
def test_an_integer_enum_or_literal_out_of_order_is_refused(
    unit: type[SharedBox], message: str
) -> None:
    """Refuse an IntEnum, a class mixing int into Enum and a Literal of integers numbered other than 0, 1, ..."""
    with pytest.raises(ValueError, match=message):
        emit([describe(unit, unit.__name__)], HEADER, "codegen_types")


def test_an_auto_int_enum_names_auto() -> None:
    """Add that auto() counts from 1 to the refusal of an IntEnum numbered 1, 2."""
    with pytest.raises(
        ValueError,
        match=rf"^AutoNumbered\.counted: IntEnum Counted has values 1, 2 {NEEDS}"
        r" \(auto\(\) counts from 1\)$",
    ):
        emit([describe(AutoNumbered, "AutoNumbered")], HEADER, "codegen_types")


class Accepted(SharedBox):
    zeroed: Zeroed
    named: Named
    flags: Literal[False, True]
    counting: Literal[0, 1, 2]


def test_enums_that_are_not_integers_or_start_at_0_are_accepted() -> None:
    """Accept a StrEnum, an int-mixing Enum numbered 0, 1 and a Literal of integers or bools numbered 0, 1, ..."""
    text = emit([describe(Accepted, "Accepted")], HEADER, "codegen_types")
    assert "enum class Zeroed : std::uint16_t {" in text
    assert "enum class Named : std::uint16_t {" in text
    assert "enum class accepted_flags : std::uint16_t {" in text
    assert "enum class accepted_counting : std::uint16_t {" in text


class mode(enum.Enum):
    FAST = 1


class Moded(SharedBox):
    mode: mode


class tone(enum.Enum):
    DARK = 1


class Toned(SharedBox):
    shape: Point | tone


@pytest.mark.parametrize(
    ("unit", "message"),
    [
        (
            Moded,
            r"^Moded\.mode: the enum mode has the name of the member that holds it",
        ),
        (
            Toned,
            r"^Toned\.shape: the enum tone has the name of the member that holds it",
        ),
    ],
)
def test_an_enum_named_as_the_member_that_holds_it_is_refused(
    unit: type[SharedBox], message: str
) -> None:
    """Refuse an enum whose type name is the name of a field or of the union member that holds it."""
    with pytest.raises(ValueError, match=message):
        emit([describe(unit, unit.__name__)], HEADER, "codegen_types")


class OtherColor(enum.Enum):
    CYAN = 1


OtherColor.__name__ = "Color"


class TwoColors(SharedBox):
    first: Color
    second: OtherColor


def test_two_enums_with_one_name_are_refused() -> None:
    """Refuse two different enum classes that both become the type Color, naming both fields."""
    with pytest.raises(
        ValueError,
        match=(
            r"^TwoColors\.first and TwoColors\.second both become the type Color;"
            r" rename one$"
        ),
    ):
        emit([describe(TwoColors, "TwoColors")], HEADER, "codegen_types")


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


@dataclass(frozen=True)
class MyPoint:
    x: float


class Cameled(SharedBox):
    shape: MyPoint | Color | np.int8


def test_union_members_are_named_in_snake_case() -> None:
    """Name each union member, its accessor and its tag after its type in snake case."""
    text = emit([describe(Cameled, "Cameled")], HEADER, "codegen_types")
    assert "struct my_point my_point; /* offset 8, MyPoint */" in text
    assert "Color color; /* offset 8, Color */" in text
    assert "auto *as_my_point() { return tag == 0 ? &my_point : nullptr; }" in text
    assert "auto *as_color() { return tag == 1 ? &color : nullptr; }" in text
    assert "#define CAMELED_SHAPE_MY_POINT 0" in text
    assert "#define CAMELED_SHAPE_COLOR 1" in text


def test_a_union_of_an_enum_compiles(
    corpus_build: tuple[Path, subprocess.CompletedProcess[str]],
) -> None:
    """Declare a union's enum member as `Color color;` and build the corpus as C and C++."""
    assert "Color color; /* offset 8, Color */" in corpus()
    result = corpus_build[1]
    assert result.returncode == 0, result.stdout + result.stderr


def test_a_header_named_after_an_enum_is_refused() -> None:
    """Refuse a header whose C++ namespace would take the name of one of its enums."""
    with pytest.raises(ValueError, match=r"Color\.h: the C\+\+ namespace Color"):
        emit([describe(Pick, "Pick")], "Color.h", "codegen_types")


def test_a_header_named_after_its_struct_is_refused() -> None:
    """Refuse a header whose C++ namespace would take the name of one of its structs."""
    with pytest.raises(ValueError, match=r"point\.h: the C\+\+ namespace point"):
        emit([describe(Point, "Point")], "point.h", "codegen_types")


@pytest.mark.parametrize("name", ["label", "blob", "tagged_name"])
def test_a_header_named_after_a_view_is_refused(name: str) -> None:
    """Refuse a header whose C++ namespace would take the name of a str or bytes view."""
    with pytest.raises(ValueError, match=rf"^{name}\.h: the C\+\+ namespace {name}"):
        emit([describe(Encoded, "Encoded")], f"{name}.h", "codegen_types")


@pytest.mark.parametrize("name", ["Color", "Level", "choices_mode", "word_str", "note"])
def test_a_header_named_after_an_enum_or_accessor_is_refused(name: str) -> None:
    """Refuse a header whose C++ namespace would take the name of an enum or of an optional's or union's accessor."""
    with pytest.raises(ValueError, match=rf"^{name}\.h: the C\+\+ namespace {name}"):
        emit([describe(Choices, "Choices")], f"{name}.h", "codegen_types")


class MemberClash(SharedBox):
    int: np.int32
    int_: np.int32


class CaseClash(SharedBox):
    v: np.int32
    V: np.int32


class Typeof(SharedBox):
    typeof: int


class Status(enum.Enum):
    OK = 1
    ERROR = 2


class Reported(SharedBox):
    status: Status
    DELETE: int
    near: float


def test_an_enum_member_named_like_a_windows_macro_compiles(tmp_path: Path) -> None:
    """Suffix an enumerator and members that windows.h defines as macros, keep their constants, and build the header."""
    text = emit([describe(Reported, "Reported")], HEADER, "codegen_types")
    result = build(text, tmp_path, "header_c", "header_cpp")
    assert result.returncode == 0, result.stdout + result.stderr
    assert "    ERROR_ = 1, /* Status.ERROR = 2 */" in text
    assert "enum { STATUS_OK = 0, STATUS_ERROR = 1 };" in text
    assert "int64_t DELETE_; /* offset 8, DELETE */" in text
    assert "#define REPORTED_FIELD_DELETE 1" in text
    assert "double near_; /* offset 16, near */" in text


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


class AddIds(SharedBox):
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


class ChoiceLists(SharedBox):
    colors: Annotated[BoundedList[Color], Capacity(3)]
    modes: Annotated[BoundedList[Literal["a", "b"]], Capacity(2)]


class PlainList(SharedBox):
    values: Annotated[list[np.int16], Capacity(3)]


class PlainSet(SharedBox):
    values: Annotated[frozenset[np.int8], Capacity(3)]


class PlainTuple(SharedBox):
    values: Annotated[tuple[np.int8, ...], Capacity(3)]


class PlainDict(SharedBox):
    values: Annotated[dict[np.int16, bool], Capacity(3)]


class Framed(SharedBox):
    frame: Annotated[np.ndarray, MaxShape((3, 4)), DType("uint16")]


@dataclass(frozen=True)
class Holder:
    inner: Annotated[BoundedList[np.int8], Capacity(2)]


class ListInList(SharedBox):
    rows: Annotated[
        BoundedList[Annotated[BoundedList[np.int8], Capacity(2)]], Capacity(3)
    ]


class ListInRecord(SharedBox):
    rows: Annotated[BoundedList[Holder], Capacity(3)]


class ListInDictValue(SharedBox):
    rows: Annotated[
        BoundedDict[np.int8, Annotated[BoundedList[np.int8], Capacity(2)]], Capacity(3)
    ]


class ListInTimedInList(SharedBox):
    rows: Annotated[BoundedList[Timed[Holder]], Capacity(3)]


@pytest.mark.parametrize(
    ("unit", "kind", "bounded"),
    [
        (PlainList, "list", "BoundedList"),
        (PlainSet, "set", "BoundedSet"),
        (PlainTuple, "list", "BoundedList"),
        (PlainDict, "dict", "BoundedDict"),
    ],
)
def test_a_plain_list_is_refused(
    unit: type[SharedBox], kind: str, bounded: str
) -> None:
    """Refuse a plain list, set, tuple or dict with a Capacity, naming the field and the bounded class to use."""
    with pytest.raises(
        ValueError,
        match=(
            rf"^{unit.__name__}\.values: a plain {kind} is not supported in a generated"
            rf" header; declare it as {bounded}$"
        ),
    ):
        emit([describe(unit, unit.__name__)], HEADER, "codegen_types")


def test_a_plain_list_item_is_refused() -> None:
    """Refuse a stream item that is a plain list, naming the item."""
    with pytest.raises(
        ValueError, match=r"^Plain\.value: a plain list is not supported"
    ):
        emit(
            [describe(Annotated[list[np.int16], Capacity(3)], "Plain")],
            HEADER,
            "codegen_types",
        )


def test_a_max_shape_array_is_refused() -> None:
    """Refuse an array declared with MaxShape, naming the type, the field and the kind."""
    with pytest.raises(
        ValueError,
        match=r"^Framed\.frame: max_array is not supported in a generated header$",
    ):
        emit([describe(Framed, "Framed")], HEADER, "codegen_types")


@pytest.mark.parametrize(
    ("unit", "inner", "outer"),
    [
        (ListInList, "list", "list"),
        (ListInRecord, "list", "list"),
        (ListInDictValue, "list", "dict"),
        (ListInTimedInList, "list", "list"),
    ],
)
def test_a_list_inside_a_list_element_is_refused(
    unit: type[SharedBox], inner: str, outer: str
) -> None:
    """Refuse a collection at any depth of a collection's element, naming the field and both kinds."""
    with pytest.raises(
        ValueError,
        match=(
            rf"^{unit.__name__}\.rows: a {inner} inside a {outer} element is not"
            r" supported in a generated header$"
        ),
    ):
        emit([describe(unit, unit.__name__)], HEADER, "codegen_types")


class OptionalWords(SharedBox):
    words: Annotated[BoundedList[Annotated[str, Capacity(5)] | None], Capacity(2)]


def test_a_list_of_optional_str_emits(tmp_path: Path) -> None:
    """Build as C and C++ a list whose elements are optional str values."""
    text = emit([describe(OptionalWords, "OptionalWords")], HEADER, "codegen_types")
    result = build(text, tmp_path, "header_c", "header_cpp")
    assert result.returncode == 0, result.stdout + result.stderr


@dataclass(frozen=True)
class Items:
    x: np.int8


class Itemised(SharedBox):
    rows: Annotated[BoundedList[Items], Capacity(2)]
    idents: Annotated[BoundedList[UUID], Capacity(2)]


def test_an_element_record_named_items_emits(tmp_path: Path) -> None:
    """Declare the items of a list of a record named Items, and of one of UUIDs, as arrays of their elements, and build them."""
    text = emit([describe(Itemised, "Itemised")], HEADER, "codegen_types")
    assert "    struct items items[2]; /* offset 4 */" in text
    assert "    uint8_t items[2][16]; /* offset 4 */" in text
    result = build(text, tmp_path, "header_c", "header_cpp")
    assert result.returncode == 0, result.stdout + result.stderr


def test_a_timed_is_a_struct_of_its_value_and_timestamp() -> None:
    """Declare a Timed as a struct of its value and timestamp_ns, and leave SBX_TIMED_MARK to codegen.h."""
    text = corpus()
    assert (
        "struct collections_reading {\n"
        "    double value; /* offset 0 */\n"
        "    int64_t timestamp_ns; /* offset 8 */\n"
        "};"
    ) in text
    assert "    sbx_bool value; /* offset 0 */" in text
    assert "SBX_TIMED_MARK" not in text


class Placed(SharedBox):
    maybe: Timed[float] | None
    either: Timed[float] | np.int8
    listed: Annotated[BoundedList[np.int16], Capacity(3)] | np.int8
    optional_list: Annotated[BoundedList[np.int16], Capacity(3)] | None
    timed_list: Timed[Annotated[BoundedList[np.int8], Capacity(2)]]


def test_a_collection_or_a_timed_in_a_choice_builds(tmp_path: Path) -> None:
    """Build as C and C++, with every layout assert, a list and a Timed as members of an optional and a union."""
    text = emit([describe(Placed, "Placed")], HEADER, "codegen_types")
    result = build(text, tmp_path, "header_c", "header_cpp")
    assert result.returncode == 0, result.stdout + result.stderr


class Aligned(SharedBox):
    narrow: Annotated[BoundedList[np.int8], Capacity(3)]
    wide: Annotated[BoundedList[np.int64], Capacity(3)]
    pairs: Annotated[BoundedDict[np.int8, float], Capacity(2)]
    marks: Annotated[BoundedDict[np.int16, bool], Capacity(2)]


def test_collection_structs_assert_their_alignment() -> None:
    """Assert each collection and item struct's alignment: its length's 4 or its largest member's alignment."""
    text = emit([describe(Aligned, "Aligned")], HEADER, "codegen_types")
    for name, alignment in [
        ("aligned_narrow", 4),
        ("aligned_wide", 8),
        ("aligned_pairs", 8),
        ("aligned_pairs_item", 8),
        ("aligned_marks", 4),
        ("aligned_marks_item", 2),
    ]:
        assert (
            f"SHAREDBOX_LAYOUT_ASSERT(SHAREDBOX_ALIGNOF(struct {name}) == {alignment});"
            in text
        ), name


@pytest.mark.parametrize(
    "name",
    ["collections_flags_invalid", "add_ids", "put_lookup", "ids", "lookup", "spare"],
)
def test_a_header_named_after_a_collection_function_is_refused(name: str) -> None:
    """Refuse a header whose C++ namespace would take the name of a collection's invalid function, helper or view."""
    with pytest.raises(ValueError, match=rf"^{name}\.h: the C\+\+ namespace {name}"):
        emit([describe(Collections, "Collections")], f"{name}.h", "codegen_types")


def test_a_class_named_like_a_set_helper_gets_another_struct_name(
    tmp_path: Path,
) -> None:
    """Rename the struct of a class named add_ids, a helper of Tags, and build the header."""
    units = [describe(AddIds, "AddIds"), describe(Tags, "Tags")]
    text = emit(units, HEADER, "codegen_types")
    assert "struct add_ids_2 {" in text
    assert "struct add_ids {" not in text
    assert re.search(
        r"add_ids\(const sharedbox::handle &box,\s+struct tags &value", text
    )
    result = build(text, tmp_path, "header_cpp")
    assert result.returncode == 0, result.stdout + result.stderr


def test_a_header_named_after_a_set_helper_is_refused() -> None:
    """Refuse a header whose C++ namespace would take the name of a set's add helper."""
    with pytest.raises(ValueError, match=r"^add_ids\.h: the C\+\+ namespace add_ids"):
        emit([describe(Tags, "Tags")], "add_ids.h", "codegen_types")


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
    corpus_build: tuple[Path, subprocess.CompletedProcess[str]], type_name: str
) -> list[str]:
    folder, built = corpus_build
    assert built.returncode == 0, built.stdout + built.stderr
    program = next(folder.rglob("validate.exe" if os.name == "nt" else "validate"))
    result = subprocess.run(
        [program, type_name], capture_output=True, text=True, check=True
    )
    return result.stdout.split()


def test_validate_names_a_bad_bool(
    corpus_build: tuple[Path, subprocess.CompletedProcess[str]],
) -> None:
    """Return 0 for a zeroed Scalars and the index of its bool field once it holds 2."""
    assert validate_output(corpus_build, "scalars")[:2] == ["0", "1"]


def test_validate_names_a_bad_bool_array_element(
    corpus_build: tuple[Path, subprocess.CompletedProcess[str]],
) -> None:
    """Return 0 for a zeroed Grid and the index of its bool array once an element holds 2."""
    assert validate_output(corpus_build, "scalars")[2:4] == ["0", "3"]


def test_validate_names_an_enum_position_past_the_last(
    corpus_build: tuple[Path, subprocess.CompletedProcess[str]],
) -> None:
    """Return 0 for the last position of an enum and of a literal, and the field's index for one past it."""
    assert validate_output(corpus_build, "scalars")[4:7] == ["0", "1", "3"]


def test_assigning_an_int_to_an_enum_fails_to_compile(tmp_path: Path) -> None:
    """Fail to compile a C++ assignment of 1 to an enum member."""
    result = build(corpus(), tmp_path, "wrong_enum")
    assert result.returncode != 0
    assert re.search(
        r"wrong_enum\.cpp.*cannot convert.*Color", result.stdout + result.stderr
    )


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


def test_validate_names_each_bad_collection(
    corpus_build: tuple[Path, subprocess.CompletedProcess[str]],
) -> None:
    """Return 0 for a zeroed Collections and the field of each length, element or timed value out of range."""
    assert validate_output(corpus_build, "collections") == [
        "0",
        "1",
        "2",
        "2",
        "3",
        "4",
        "4",
        "11",
        "0",
    ]
