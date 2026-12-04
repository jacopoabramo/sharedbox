from __future__ import annotations

import ctypes
import dataclasses
import datetime
import decimal
import enum
import functools
import math
import operator
import sys
import uuid
from typing import TYPE_CHECKING, Annotated, Any, Literal

import numpy as np
import pytest
from hypothesis import given
from hypothesis import strategies as st

from sharedbox import (
    BoundedDict,
    BoundedList,
    BoundedSet,
    Capacity,
    DType,
    MaxShape,
    Shape,
    Timed,
)
from sharedbox._arrays import DLPACK
from sharedbox._layout import build_layout
from sharedbox._types import NUMPY_SCALARS, TypeSpec

if TYPE_CHECKING:
    CType = type[
        ctypes._SimpleCData[Any] | ctypes.Structure | ctypes.Union | ctypes.Array[Any]
    ]
    Fields = list[tuple[str, CType]]
Strategy = st.SearchStrategy[Any]


def structure(fields: Fields) -> type[ctypes.Structure]:
    class Struct(ctypes.Structure):
        _fields_ = fields

    return Struct


def aligned(fields: Fields) -> type[ctypes.Structure]:
    class Struct(ctypes.Structure):
        _align_ = 64
        _fields_ = fields

    return Struct


def overlay(fields: Fields) -> type[ctypes.Union]:
    class Overlay(ctypes.Union):
        _fields_ = fields

    return Overlay


def offset(ctype: CType, name: str) -> int:
    return int(getattr(ctype, name).offset)


STAMPED = structure(
    [
        ("count", ctypes.c_int64),
        ("offset", ctypes.c_int16),
        ("flags", ctypes.c_uint8),
        ("reserved", ctypes.c_uint8 * 5),
    ]
)
LEAVES: dict[str, CType] = {
    "bool": ctypes.c_uint8,
    "int": ctypes.c_int64,
    "float": ctypes.c_double,
    "complex": structure([("real", ctypes.c_double), ("imag", ctypes.c_double)]),
    "date": ctypes.c_int32,
    "time": STAMPED,
    "datetime": STAMPED,
    "timedelta": ctypes.c_int32 * 3,
    "uuid": ctypes.c_uint8 * 16,
    "int8": ctypes.c_int8,
    "int16": ctypes.c_int16,
    "int32": ctypes.c_int32,
    "uint8": ctypes.c_uint8,
    "uint16": ctypes.c_uint16,
    "uint32": ctypes.c_uint32,
    "uint64": ctypes.c_uint64,
    "float16": ctypes.c_uint16,
    "float32": ctypes.c_float,
    "complex64": structure([("real", ctypes.c_float), ("imag", ctypes.c_float)]),
    "datetime64": ctypes.c_int64,
    "enum": ctypes.c_uint16,
    "literal": ctypes.c_uint16,
    "flag": ctypes.c_uint64,
}


def checked_ctype(spec: TypeSpec) -> CType:
    """Return the ctypes type of `spec`, asserting at every level that its members sit where ctypes puts them and that its size and alignment match."""
    members = [checked_ctype(m.type) for m in spec.members]
    offsets: list[int] = []
    ctype: CType
    match spec.kind:
        case "record" | "tuple":
            ctype = structure([(f"m{i}", t) for i, t in enumerate(members)])
            offsets = [offset(ctype, f"m{i}") for i in range(len(members))]
        case "optional":
            ctype = structure([("present", ctypes.c_uint8), ("value", members[0])])
            offsets = [offset(ctype, "value")]
        case "union":
            value = overlay([(f"m{i}", t) for i, t in enumerate(members)])
            ctype = structure([("tag", ctypes.c_uint8), ("value", value)])
            offsets = [offset(ctype, "value")] * len(members)
        case "timed":
            ctype = structure([("value", members[0]), ("stamp", ctypes.c_int64)])
            offsets = [offset(ctype, "value")]
        case "list" | "set":
            items = members[0] * spec.capacity
            ctype = structure([("length", ctypes.c_uint32), ("items", items)])
            offsets = [offset(ctype, "items")]
        case "dict":
            pair = structure([("key", members[0]), ("value", members[1])])
            ctype = structure(
                [("length", ctypes.c_uint32), ("items", pair * spec.capacity)]
            )
            offsets = [offset(pair, "key"), offset(pair, "value")]
        case "str" | "bytes" | "decimal":
            ctype = structure(
                [("length", ctypes.c_uint32), ("data", ctypes.c_char * spec.capacity)]
            )
        case "array" | "max_array":
            name, dims = spec.text.split("(")[1].rstrip(")").split(",")
            data = math.prod(map(int, dims.split("x"))) * DLPACK[name][1] // 8
            line: Fields = (
                [("shape", ctypes.c_uint8 * 64)] if spec.kind == "max_array" else []
            )
            ctype = aligned([*line, ("data", ctypes.c_uint8 * data)])
        case kind:
            ctype = LEAVES[kind]
    assert [m.offset for m in spec.members] == offsets, spec.text
    assert spec.size == ctypes.sizeof(ctype), spec.text
    assert spec.alignment == ctypes.alignment(ctype), spec.text
    return ctype


def layout_spec(record: type) -> TypeSpec:
    holder = type(
        "Holder", (), {"__annotations__": {"value": record}, "__module__": "props"}
    )
    spec = build_layout(holder).fields[0].type
    assert spec is not None
    return spec


def text(kinds: list[type]) -> Strategy:
    return st.builds(
        lambda kind, size: Annotated[kind, Capacity(size)],
        st.sampled_from(kinds),
        st.integers(1, 64),
    )


PLAIN = st.sampled_from(
    [
        bool,
        int,
        float,
        complex,
        datetime.date,
        datetime.time,
        datetime.datetime,
        datetime.timedelta,
        uuid.UUID,
    ]
)
NUMPY = st.sampled_from([np.dtype(name).type for name in NUMPY_SCALARS])
ENUMS = st.integers(1, 6).map(
    lambda n: enum.IntEnum("Level", {f"m{i}": i for i in range(n)})
)
FLAGS = st.integers(1, 6).map(lambda n: enum.Flag("Bits", [f"b{i}" for i in range(n)]))
LITERALS = st.lists(st.integers(-5, 5), min_size=1, max_size=4, unique=True).map(
    lambda values: Literal.__getitem__(tuple(values))
)
SCALARS = st.one_of(
    PLAIN, NUMPY, text([str, bytes, decimal.Decimal]), ENUMS, FLAGS, LITERALS
)
KEYS = st.one_of(
    st.sampled_from(
        [
            bool,
            int,
            datetime.date,
            datetime.timedelta,
            uuid.UUID,
            np.int8,
            np.int16,
            np.int32,
            np.uint8,
            np.uint16,
            np.uint32,
            np.uint64,
        ]
    ),
    text([str, bytes]),
)
CAPACITY = st.integers(1, 8)


@st.composite
def unions(draw: st.DrawFn) -> Any:
    """Draw a union of two or three record-free scalars that no value could belong to twice."""
    size = draw(st.integers(1, 64))
    choices = {
        "bool": bool,
        "int": int,
        "float": float,
        "complex": complex,
        "date": datetime.date,
        "time": datetime.time,
        "datetime": datetime.datetime,
        "timedelta": datetime.timedelta,
        "uuid": uuid.UUID,
        "str": Annotated[str, Capacity(size)],
        "bytes": Annotated[bytes, Capacity(size)],
    }
    names = draw(
        st.lists(st.sampled_from(sorted(choices)), min_size=2, max_size=3, unique=True)
    )
    return functools.reduce(operator.or_, (choices[name] for name in names))


COLLECTIONS = st.one_of(
    st.builds(
        lambda element, size: Annotated[
            BoundedList.__class_getitem__(element), Capacity(size)
        ],
        SCALARS,
        CAPACITY,
    ),
    st.builds(
        lambda element, size: Annotated[
            BoundedSet.__class_getitem__(element), Capacity(size)
        ],
        KEYS,
        CAPACITY,
    ),
    st.builds(
        lambda key, value, size: Annotated[
            BoundedDict.__class_getitem__((key, value)), Capacity(size)
        ],
        KEYS,
        SCALARS,
        CAPACITY,
    ),
)
LEAF_HINTS = st.one_of(SCALARS, COLLECTIONS, unions())
TIMEDS = SCALARS.map(lambda value: Timed.__class_getitem__(value))


def make_record(hints: list[Any]) -> type:
    return dataclasses.make_dataclass(
        "Rec", [(f"m{i}", hint) for i, hint in enumerate(hints)]
    )


def hints(depth: int) -> Strategy:
    """Draw an annotation with records, tuples and optionals nested up to `depth` levels."""
    if depth == 0:
        return LEAF_HINTS
    inner = hints(depth - 1)
    return st.one_of(
        LEAF_HINTS,
        TIMEDS,
        st.lists(inner, min_size=1, max_size=4).map(make_record),
        st.lists(inner, min_size=1, max_size=3).map(
            lambda items: tuple.__class_getitem__(tuple(items))
        ),
        inner.map(lambda hint: hint | None),
    )


def records(depth: int) -> Strategy:
    return st.lists(hints(depth - 1), min_size=1, max_size=4).map(make_record)


@st.composite
def arrays(draw: st.DrawFn) -> Any:
    """Draw an array of whole 64-byte lines, which ctypes pads to the same size, or a `MaxShape` array of any size."""
    name, size = draw(
        st.sampled_from([("uint8", 1), ("int16", 2), ("float32", 4), ("float64", 8)])
    )
    rest = tuple(draw(st.lists(st.integers(1, 3), max_size=2)))
    first = draw(st.integers(1, 4)) * 64 // size
    if draw(st.booleans()):
        dims = tuple(draw(st.lists(st.integers(1, 5), min_size=1, max_size=3)))
        return Annotated[np.ndarray, MaxShape(dims), DType(name)]
    return Annotated[np.ndarray, Shape((first, *rest)), DType(name)]


@st.composite
def array_records(draw: st.DrawFn, depth: int) -> type:
    """Draw a record holding an array, nested in records only, as an array may be."""
    members = hints(1)
    if depth > 1:
        members = st.one_of(members, array_records(depth - 1))
    before = draw(st.lists(members, max_size=2))
    after = draw(st.lists(members, max_size=2))
    return make_record([*before, draw(arrays()), *after])


@given(records(3))
def test_records_lay_out_as_ctypes_does(record: type) -> None:
    """Give every member the offset, and every type the size and alignment, that ctypes gives the same struct."""
    checked_ctype(layout_spec(record))


@pytest.mark.skipif(sys.version_info < (3, 13), reason="ctypes has _align_ from 3.13")
@given(array_records(2))
def test_records_with_arrays_lay_out_as_ctypes_does(record: type) -> None:
    """Give every member of a record holding arrays the offset, and every type the size and alignment, that ctypes gives the same struct."""
    checked_ctype(layout_spec(record))
