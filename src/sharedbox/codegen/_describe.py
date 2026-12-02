"""Language-neutral descriptions of box classes and stream item types, taken from sharedbox's layout."""

from __future__ import annotations

import ast
import enum
import inspect
import struct
import textwrap
from collections.abc import Mapping
from dataclasses import dataclass, field
from types import MappingProxyType

from .._arrays import DLPACK
from .._box import SharedBox, fields
from .._layout import REF_SIZE
from .._stream import item_of
from .._types import BOUNDED, CODES, TypeSpec, is_box_class, round_up

DTYPES: dict[tuple[int, int], str] = {pair: name for name, pair in DLPACK.items()}
BOUNDED_NAMES = {"list": "BoundedList", "set": "BoundedSet", "dict": "BoundedDict"}
"""The bounded class that declares each collection kind."""


@dataclass(frozen=True)
class TypeDesc:
    """How one field, member or item is stored."""

    kind: str
    """A key of the kind table, such as `"int"` or `"record"`, or `"ref"`."""
    code: int
    size: int
    alignment: int
    capacity: int = 0
    """Most bytes of a `str`, `bytes` or `decimal`; most elements of a list, set or dict."""
    members: tuple[MemberDesc, ...] = ()
    extra: Mapping[str, object] = field(default_factory=dict)
    """What a kind needs beyond its size, such as an array's `dtype` and `dims`, or a collection's `slots`
    and `stride`, where its first slot starts and how many bytes each slot takes, and `bounded`, the
    name of its bounded class or `""` for a plain one. A timed value's `timestamp_offset` is where its
    timestamp starts."""
    label: str = ""
    """The Python type's name, for union members and comments."""


@dataclass(frozen=True)
class MemberDesc:
    """A field of a box or a member of a described type, at its offset in the enclosing value."""

    name: str
    """The Python name; a tuple member's position."""
    offset: int
    type: TypeDesc
    doc: str = ""


@dataclass(frozen=True)
class BoxDesc:
    """A box class and its record."""

    name: str
    """The name the type is given in the header."""
    qualname: str
    """`module.qualname` of the class."""
    schema_hash: int
    record_size: int
    fields: tuple[MemberDesc, ...]
    """In declaration order, with offsets from the start of the record."""
    doc: str = ""


@dataclass(frozen=True)
class ItemDesc:
    """A stream item type."""

    name: str
    """The name the type is given in the header."""
    qualname: str
    """`module.qualname` of a class, or the repr of any other type."""
    schema_hash: int
    type: TypeDesc
    doc: str = ""


def describe(
    obj: object, name: str, classes: set[type] | None = None
) -> BoxDesc | ItemDesc:
    """Describe the `SharedBox` subclass or stream item type `obj`, naming it `name`.

    A box class `obj`, each record class met at any depth and the base classes of both are added
    to `classes` when it is given.

    Raises
    ------
    TypeError
        If `obj` is neither a `SharedBox` subclass nor a type a stream can carry.
    """
    if obj is SharedBox:
        raise TypeError(f"{name}: SharedBox itself has no fields; pass a subclass")
    if classes is None:
        classes = set()
    if is_box_class(obj):
        classes.update(obj.__mro__)
        layout = obj.__layout__
        doc, attributes = docs(obj)
        written = {f.name: f.doc for f in fields(obj)}
        return BoxDesc(
            name,
            qualified(obj),
            layout.schema_hash,
            layout.record_size,
            tuple(
                MemberDesc(
                    spec.name,
                    spec.offset,
                    TypeDesc("ref", CODES["ref"], REF_SIZE, 8)
                    if spec.type is None
                    else type_desc(spec.type, classes),
                    written.get(spec.name) or attributes.get(spec.name, ""),
                )
                for spec in layout.fields
            ),
            doc,
        )
    try:
        item = item_of(obj, name)
    except TypeError as error:
        raise TypeError(
            f"{name}: neither a SharedBox subclass nor a stream item type ({error})"
        ) from error
    return ItemDesc(
        name,
        qualified(obj),
        item.schema_hash,
        type_desc(item.spec, classes),
        docs(obj)[0] if isinstance(obj, type) else "",
    )


def type_desc(spec: TypeSpec, classes: set[type]) -> TypeDesc:
    """Describe how values of `spec` are stored, adding each record, enum and flag class met, and its bases, to `classes`."""
    owner = spec.info[1] if spec.kind == "record" else None
    attributes: dict[str, str] = {}
    if isinstance(owner, type):
        classes.update(owner.__mro__)
        attributes = docs(owner)[1]
    members = tuple(
        MemberDesc(
            m.name or str(i),
            m.offset,
            type_desc(m.type, classes),
            attributes.get(m.name, ""),
        )
        for i, m in enumerate(spec.members)
    )
    extra: dict[str, object] = {}
    match spec.kind:
        case "array" | "max_array":
            code, bits, _, ndim = struct.unpack_from("<BBHB3x", spec.after)
            extra["dtype"] = DTYPES[code, bits]
            extra["dims"] = struct.unpack_from(f"<{ndim}Q", spec.after, 8)
        case "enum":
            classes.update(spec.info[0].__mro__)
            extra["names"] = tuple(m.name for m in spec.info[1])
            extra["values"] = tuple(m.value for m in spec.info[1])
            if issubclass(spec.info[0], int):
                extra["numbers"] = tuple(int(m) for m in spec.info[1])
        case "flag":
            classes.update(spec.info[0].__mro__)
            extra["bits"] = tuple(
                (name, m.value) for name, m in spec.info[0].__members__.items()
            )
        case "literal":
            extra["values"] = spec.info[0]
            classes.update(
                cls
                for value in spec.info[0]
                if isinstance(value, enum.Enum)
                for cls in type(value).__mro__
            )
        case "list" | "set":
            element = spec.members[0].type
            extra["slots"] = spec.alignment
            extra["stride"] = round_up(element.size, element.alignment)
        case "dict":
            key, value = spec.members
            extra["slots"] = spec.alignment
            extra["stride"] = round_up(
                value.offset + value.type.size,
                max(key.type.alignment, value.type.alignment),
            )
        case "timed":
            extra["timestamp_offset"] = round_up(spec.members[0].type.size, 8)
    if spec.kind in BOUNDED_NAMES:
        bounded = spec.exact is not None and issubclass(spec.exact, BOUNDED)
        extra["bounded"] = BOUNDED_NAMES[spec.kind] if bounded else ""
    return TypeDesc(
        spec.kind,
        spec.code,
        spec.size,
        spec.alignment,
        spec.capacity,
        members,
        MappingProxyType(extra),
        spec.exact.__name__ if spec.exact is not None else "",
    )


def qualified(obj: object) -> str:
    if isinstance(obj, type):
        return f"{obj.__module__}.{obj.__qualname__}"
    return repr(obj)


def docs(cls: type) -> tuple[str, dict[str, str]]:
    """Return the docstring written in `cls`'s source and those under its annotated attributes, base classes included.

    A class without source has neither.
    """
    found: dict[str, str] = {}
    own = ""
    for i, owner in enumerate(cls.__mro__):
        if owner in (SharedBox, object):
            continue
        try:
            source = textwrap.dedent(inspect.getsource(owner))
        except (OSError, TypeError):
            continue
        node = ast.parse(source).body[0]
        if not isinstance(node, ast.ClassDef):
            continue
        if i == 0:
            own = ast.get_docstring(node) or ""
        for statement, after in zip(node.body, node.body[1:], strict=False):
            if (
                isinstance(statement, ast.AnnAssign)
                and isinstance(statement.target, ast.Name)
                and isinstance(after, ast.Expr)
                and isinstance(after.value, ast.Constant)
                and isinstance(after.value.value, str)
            ):
                found.setdefault(
                    statement.target.id, inspect.cleandoc(after.value.value)
                )
    return own, found
