from dataclasses import KW_ONLY, dataclass
from decimal import Decimal
from typing import Annotated, Any, ClassVar

import numpy as np
import pytest

from sharedbox import DType, MaxShape, Shape, SharedBox
from sharedbox._layout import Capacity, build_layout, class_identity


class Sample:
    flag: bool
    count: int
    ratio: float
    label: Annotated[str, Capacity(10)]
    blob: Annotated[bytes, Capacity(3)]
    registry: ClassVar[int] = 0
    _private: int


def test_fields_are_placed_in_declared_order() -> None:
    """Place each field after the one declared before it, at a multiple of its alignment."""
    layout = build_layout(Sample)
    assert [(f.name, f.kind, f.offset, f.capacity) for f in layout.fields] == [
        ("flag", "bool", 0, 1),
        ("count", "int", 8, 8),
        ("ratio", "float", 16, 8),
        ("label", "str", 24, 10),
        ("blob", "bytes", 40, 3),
    ]
    assert layout.record_size == 48
    assert layout.by_name["label"].native == (24, 10, 3)
    assert layout.by_name["flag"].native == (0, 1, 0)


@dataclass(frozen=True)
class Small:
    a: np.int8
    b: np.int32
    c: np.int16


class Holder:
    a: np.int8
    b: np.int32
    c: np.int16
    small: Small


def test_record_members_are_placed_in_declared_order() -> None:
    """Place fields and record members in declared order with C padding, and round a record up to its alignment."""
    layout = build_layout(Holder)
    assert [f.offset for f in layout.fields] == [0, 4, 8, 12]
    small = layout.by_name["small"].type
    assert small is not None
    assert [m.offset for m in small.members] == [0, 4, 8]
    assert small.size == 12
    assert layout.record_size == 24


@pytest.mark.parametrize("kind", [str, bytes, Decimal])
@pytest.mark.parametrize(
    ("capacity", "size"), [(1, 8), (5, 12), (8, 12), (9, 16), (1 << 20, (1 << 20) + 4)]
)
def test_text_takes_its_capacity_rounded_to_four(
    kind: type, capacity: int, size: int
) -> None:
    """Size a str, bytes and Decimal at round_up(4 + capacity, 4)."""

    One = type(
        "One",
        (),
        {
            "__annotations__": {
                "value": Annotated[kind, Capacity(capacity)],
                "after": np.int8,
            }
        },
    )
    layout = build_layout(One)
    assert layout.by_name["after"].offset == size
    assert layout.fields[0].capacity == capacity


class Rounded:
    a: np.int8
    b: Annotated[str, Capacity(5)]
    c: np.int16


def test_members_follow_a_rounded_str() -> None:
    """Place int8, str of capacity 5 and int16 at 0, 4 and 16, in a box record of 24 bytes, a multiple of 8."""
    layout = build_layout(Rounded)
    assert [f.offset for f in layout.fields] == [0, 4, 16]
    assert layout.record_size == 24


def test_max_array_rounds_to_64() -> None:
    """Size a float64 MaxShape(3) array at 128 bytes."""

    class Grown:
        data: Annotated[np.ndarray, MaxShape((3,)), DType("float64")]

    assert build_layout(Grown).record_size == 128


@dataclass(frozen=True)
class Ruler:
    marks: Annotated[np.ndarray, Shape((3,)), DType("float32")]
    after: int


def test_fixed_array_keeps_its_data_size() -> None:
    """Place a float32 Shape((3,)) array at size 12 with an int after it at 16, in a record of alignment 64 and size 64."""

    class Holder:
        ruler: Ruler

    ruler = build_layout(Holder).by_name["ruler"].type
    assert ruler is not None
    assert [(m.offset, m.type.size) for m in ruler.members] == [(0, 12), (16, 8)]
    assert (ruler.alignment, ruler.size) == (64, 64)


def test_check_refuses_what_a_write_would() -> None:
    """Check that Layout.check accepts an int for an int field and raises TypeError for a str."""
    layout = build_layout(Sample)
    spec = layout.by_name["count"]
    layout.check(spec, 3)
    with pytest.raises(TypeError, match="Sample.count expects int, got str"):
        layout.check(spec, "3")


def test_kw_only_leaves_the_schema_hash_unchanged() -> None:
    """Check that the KW_ONLY marker and the kw_only keyword give the same schema hash."""

    class Mixed(SharedBox, identity="tests.Mixed"):
        a: int
        _: KW_ONLY
        b: int

    class KwMixed(SharedBox, identity="tests.Mixed", kw_only=True):
        a: int
        b: int

    assert Mixed.__layout__.schema_hash == KwMixed.__layout__.schema_hash


def test_float_field_accepts_int() -> None:
    """Check that a float field spec accepts an int."""
    layout = build_layout(Sample)
    layout.check(layout.by_name["ratio"], 2)


@pytest.mark.parametrize(
    ("name", "value", "error"),
    [
        ("flag", 1, TypeError),
        ("count", True, TypeError),
        ("count", 2**63, OverflowError),
        ("ratio", "1.0", TypeError),
        ("label", b"bytes", TypeError),
        ("label", "é" * 6, ValueError),
        ("blob", b"four", ValueError),
    ],
)
def test_encode_rejects(name: str, value: object, error: type[Exception]) -> None:
    """Check that each invalid value for a field spec raises the expected error."""
    layout = build_layout(Sample)
    with pytest.raises(error):
        layout.check(layout.by_name[name], value)


def test_unsupported_annotation() -> None:
    """Check that a field annotated with an unsupported type raises TypeError naming the field."""

    class Bad:
        items: list[int]

    with pytest.raises(TypeError, match="items"):
        build_layout(Bad)


def test_str_without_capacity() -> None:
    """Check that a str field without a Capacity raises TypeError naming the field."""

    class Bad:
        text: str

    with pytest.raises(TypeError, match="text"):
        build_layout(Bad)


def test_class_without_fields() -> None:
    """Check that a class with no fields raises TypeError."""

    class Empty:
        pass

    with pytest.raises(TypeError):
        build_layout(Empty)


def test_capacity_bounds() -> None:
    """Check that Capacity raises ValueError for zero and for more than 1 MiB."""
    with pytest.raises(ValueError):
        Capacity(0)
    with pytest.raises(ValueError):
        Capacity((1 << 20) + 1)


def test_spawned_main_module_has_the_same_identity() -> None:
    """Check that classes in __main__ and __mp_main__ share an identity and a schema hash."""
    parent = type("Box", (), {"__annotations__": {"x": int}, "__module__": "__main__"})
    child = type(
        "Box", (), {"__annotations__": {"x": int}, "__module__": "__mp_main__"}
    )
    assert class_identity(parent) == class_identity(child) == "__main__.Box"
    assert build_layout(parent).schema_hash == build_layout(child).schema_hash


def test_schema_hash_matches_the_published_vector() -> None:
    """Check that the schema hash of a known class matches the published value and changes with the identity."""
    motor = type(
        "Motor",
        (),
        {
            "__annotations__": {
                "position": int,
                "enabled": bool,
                "label": Annotated[str, Capacity(32)],
            },
            "__module__": "__main__",
        },
    )
    assert build_layout(motor).schema_hash == 0x82CE467598596A72
    assert (
        build_layout(motor, identity="__main__.Motor").schema_hash == 0x82CE467598596A72
    )
    assert build_layout(motor, identity="motor/2").schema_hash != 0x82CE467598596A72


def test_numpy_kinds_match_the_published_vector() -> None:
    """Check that a class of the fixed-width and datetime64 kinds has the published schema hash."""
    scale = type(
        "Scale",
        (),
        {
            "__annotations__": {
                "grams": np.uint16,
                "reading": np.float32,
                "raw": np.int64,
                "left_at": np.datetime64,
                "parts": Annotated[list[np.int8], Capacity(4)],
            },
            "__module__": "__main__",
        },
    )
    assert build_layout(scale, identity="scale/1").schema_hash == 0x3C1107337E5BF226


def test_numpy_types_that_keep_their_kinds_hash_as_python_types() -> None:
    """Check that np.int64 and np.bool_ fields give the schema hash of int and bool fields."""

    def plain(raw: type, ok: type) -> type:
        return type(
            "Plain",
            (),
            {"__annotations__": {"raw": raw, "ok": ok}, "__module__": "__main__"},
        )

    assert (
        build_layout(plain(np.int64, np.bool_), identity="plain/1").schema_hash
        == build_layout(plain(int, bool), identity="plain/1").schema_hash
    )


def test_schema_hash_tracks_layout() -> None:
    """Check that the schema hash is stable for one class and differs across class names and field types."""

    class A:
        x: int

    class B:
        x: int

    class A2:
        x: float

    A2.__qualname__ = A.__qualname__
    assert build_layout(A).schema_hash == build_layout(A).schema_hash
    assert build_layout(A).schema_hash != build_layout(B).schema_hash
    assert build_layout(A).schema_hash != build_layout(A2).schema_hash


def test_a_reference_field_is_aligned_to_8_and_hashed_by_identity() -> None:
    """Check that a reference field starts at a multiple of 8 and is hashed by the identity of its class."""

    class Motor(SharedBox, identity="motor/1"):
        position: int

    stage = type(
        "Stage",
        (),
        {
            "__annotations__": {
                "label": Annotated[str, Capacity(4)],
                "motor": Motor | None,
            },
            "__module__": "__main__",
        },
    )
    layout = build_layout(stage)
    assert layout.by_name["label"].offset == 0
    assert layout.by_name["motor"].native == (8, 256, 5)
    assert layout.refs == (layout.by_name["motor"],)
    assert layout.schema_hash == 0xE58153F79AA6FDF6
    required = type(
        "Stage",
        (),
        {
            "__annotations__": {"label": Annotated[str, Capacity(4)], "motor": Motor},
            "__module__": "__main__",
        },
    )
    assert build_layout(required).schema_hash == 0xE33FFD91E10FAB6D


@pytest.mark.parametrize("size", [2.5, True, "8"])
def test_capacity_refuses_a_size_that_is_not_an_int(size: Any) -> None:
    """Raise TypeError for a capacity given as a float, a bool or a str."""
    with pytest.raises(TypeError, match="capacity must be an int"):
        Capacity(size)
