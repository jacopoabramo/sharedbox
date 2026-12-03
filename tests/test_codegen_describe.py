import enum
from typing import Annotated

import numpy as np
import pytest
from codegen_types import (
    Burst,
    Choices,
    Collections,
    Color,
    Grid,
    Nested,
    Pair,
    Point,
    Scalars,
)

from sharedbox import (
    BoundedDict,
    BoundedList,
    BoundedSet,
    Capacity,
    SharedBox,
    Timed,
    get_schema_hash,
)
from sharedbox._stream import item_of
from sharedbox._types import TypeSpec
from sharedbox.codegen._describe import BoxDesc, ItemDesc, TypeDesc, describe


def same_layout(desc: TypeDesc, spec: TypeSpec) -> None:
    assert (desc.kind, desc.size, desc.alignment, desc.capacity) == (
        spec.kind,
        spec.size,
        spec.alignment,
        spec.capacity,
    )
    assert [m.offset for m in desc.members] == [m.offset for m in spec.members]
    for member, inner in zip(desc.members, spec.members, strict=True):
        same_layout(member.type, inner.type)


@pytest.mark.parametrize("cls", [Scalars, Grid, Nested, Choices, Collections])
def test_a_box_description_has_the_layout_offsets(cls: type[SharedBox]) -> None:
    """Take every field's offset, the record size and the hash from the class's layout."""
    desc = describe(cls, cls.__name__)
    assert isinstance(desc, BoxDesc)
    layout = cls.__layout__
    assert [f.name for f in desc.fields] == [f.name for f in layout.fields]
    for member in desc.fields:
        spec = layout.by_name[member.name]
        assert member.offset == spec.offset
        assert spec.type is not None
        same_layout(member.type, spec.type)
    assert desc.record_size == layout.record_size
    assert desc.schema_hash == get_schema_hash(cls)


def test_a_box_description_names_array_dimensions_and_tuple_members() -> None:
    """Give an array its dtype and dimensions, and tuple members their positions."""
    grid = describe(Grid, "Grid")
    nested = describe(Nested, "Nested")
    assert isinstance(grid, BoxDesc)
    assert isinstance(nested, BoxDesc)
    assert dict(grid.fields[0].type.extra) == {"dtype": "float32", "dims": (2, 3)}
    assert [m.name for m in nested.fields[1].type.members] == ["0", "1"]
    assert nested.fields[0].type.label == "Point"


@pytest.mark.parametrize("obj", [Point, Pair, Burst])
def test_an_item_description_has_the_spec_layout(obj: object) -> None:
    """Take an item's size, alignment and member offsets from its stream spec."""
    desc = describe(obj, "Item")
    assert isinstance(desc, ItemDesc)
    same_layout(desc.type, item_of(obj).spec)
    assert desc.schema_hash == get_schema_hash(obj)


def test_docs_come_from_fields_and_docstrings() -> None:
    """Read a field's doc from field() or its docstring, and the box's from the class."""
    desc = describe(Scalars, "Scalars")
    assert isinstance(desc, BoxDesc)
    docs = {f.name: f.doc for f in desc.fields}
    assert docs["flag"] == "Set when the run is armed."
    assert docs["count"] == "Samples taken so far."
    assert docs["rate"] == ""
    assert desc.doc == "One field of each fixed-size scalar kind."
    assert desc.qualname == "codegen_types.Scalars"


def test_describe_refuses_what_is_neither() -> None:
    """Refuse an object that is neither a box class nor a stream item type."""
    with pytest.raises(TypeError, match="x"):
        describe(object(), "x")
    with pytest.raises(TypeError, match="SharedBox"):
        describe(SharedBox, "SharedBox")


def test_choice_descriptions_carry_names_bits_and_values() -> None:
    """Give an enum its names and values, an integer enum its integers, a flag its bits and a literal its values."""
    desc = describe(Choices, "Choices")
    assert isinstance(desc, BoxDesc)
    extra = {f.name: dict(f.type.extra) for f in desc.fields}
    assert extra["color"] == {
        "names": ("RED", "GREEN", "BLUE"),
        "values": (10, 20, 30),
    }
    assert extra["level"] == {
        "names": ("LOW", "HIGH"),
        "values": (0, 1),
        "numbers": (0, 1),
    }
    assert extra["access"] == {"bits": (("READ", 1), ("WRITE", 4))}
    assert extra["perms"] == {"bits": (("READ", 1), ("WRITE", 2), ("ADMIN", 12))}
    assert extra["mode"] == {"values": ("fast", 3, None, True, b"x", Color.RED)}


class Aliased(enum.Flag):
    READ = 1
    VIEW = 1
    ALL = 7


def test_flag_bits_include_aliases_and_members_of_several_bits() -> None:
    """List every member of a flag by name, an alias and a member of several bits included."""
    desc = describe(Aliased, "Aliased")
    assert isinstance(desc, ItemDesc)
    assert desc.type.extra["bits"] == (("READ", 1), ("VIEW", 1), ("ALL", 7))


class Points(BoundedList[np.int8]):
    pass


@pytest.mark.parametrize(
    ("hint", "kind", "bounded"),
    [
        (Annotated[BoundedList[np.int8], Capacity(2)], "list", "BoundedList"),
        (Annotated[BoundedSet[np.int8], Capacity(2)], "set", "BoundedSet"),
        (
            Annotated[BoundedDict[np.int8, np.int8], Capacity(2)],
            "dict",
            "BoundedDict",
        ),
        (Annotated[Points, Capacity(2)], "list", "BoundedList"),
        (Annotated[list[np.int8], Capacity(2)], "list", ""),
        (Annotated[tuple[np.int8, ...], Capacity(2)], "list", ""),
        (Annotated[frozenset[np.int8], Capacity(2)], "set", ""),
        (Annotated[dict[np.int8, np.int8], Capacity(2)], "dict", ""),
    ],
)
def test_a_collection_description_names_its_bounded_class(
    hint: object, kind: str, bounded: str
) -> None:
    """Name the bounded class of a collection, whatever subclass declares it, and leave the name empty for a plain one."""
    desc = describe(hint, "Item")
    assert isinstance(desc, ItemDesc)
    assert (desc.type.kind, desc.type.extra["bounded"]) == (kind, bounded)


@pytest.mark.parametrize(
    ("value", "offset"),
    [
        (np.int8, 8),
        (Annotated[str, Capacity(20)], 24),
        (Annotated[str, Capacity(21)], 32),
    ],
)
def test_a_timed_description_gives_the_offset_of_its_timestamp(
    value: object, offset: int
) -> None:
    """Start the timestamp of a Timed at the size of its value rounded up to a multiple of 8."""
    desc = describe(Timed[value], "Item")  # type: ignore[valid-type]
    assert isinstance(desc, ItemDesc)
    assert desc.type.kind == "timed"
    assert desc.type.extra["timestamp_offset"] == offset
