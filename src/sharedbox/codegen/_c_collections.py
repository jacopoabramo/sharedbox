"""C forms of the collection kinds, lists, sets and dicts, and of `Timed` values."""

from __future__ import annotations

import re
import textwrap
from dataclasses import dataclass
from typing import TYPE_CHECKING

from .._types import CODES
from ._describe import BOUNDED_NAMES, MemberDesc, TypeDesc

if TYPE_CHECKING:
    from collections.abc import Sequence

    from ._c import Context

INT64 = TypeDesc("int", CODES["int"], 8, 8)
"""The type of a `Timed` value's `timestamp_ns`."""


def slots_of(t: TypeDesc) -> tuple[int, int]:
    """Return where `t`'s first slot starts and how many bytes each slot takes."""
    slots, stride = t.extra["slots"], t.extra["stride"]
    assert isinstance(slots, int) and isinstance(stride, int)
    return slots, stride


def known(t: TypeDesc, ctx: Context) -> str | None:
    return next((c for k, c in ctx.known if k == t), None)


def slot_members(t: TypeDesc) -> tuple[MemberDesc, ...]:
    """Return the members of one slot of `t`: the element as `value`, or a dict's `key` and `value`."""
    if t.kind == "dict":
        return tuple(
            MemberDesc(name, m.offset, m.type)
            for name, m in zip(("key", "value"), t.members, strict=True)
        )
    return (MemberDesc("value", 0, t.members[0].type),)


def bare(t: TypeDesc) -> bool:
    """Whether the items of `t` are its elements, declared as an array of them.

    False for a dict, and for an element that takes several C members, a str's or bytes' length
    and characters, or leaves padding in its slot: those items need a struct of their own. The
    test reads the kind, because declaring a member can define a type.
    """
    if t.kind == "dict":
        return False
    element = t.members[0].type
    return element.size == slots_of(t)[1] and element.kind not in ("str", "bytes")


def bare_items(declaration: str, capacity: int) -> str:
    """Return `declaration`, the member `items`, as an array of `capacity` of its type.

    Only the name that ends the declaration, before any array size, becomes the array: a struct
    or enum type named `items` keeps its name.
    """
    return re.sub(r"\bitems(?=(?:\[\d+\])*;$)", f"items[{capacity}]", declaration)


def collection_in(t: TypeDesc) -> str | None:
    """Return the kind of a list, set or dict that `t` is or holds at any depth, or None."""
    if t.kind in BOUNDED_NAMES:
        return t.kind
    return next(
        (kind for m in t.members if (kind := collection_in(m.type)) is not None), None
    )


NOTES = {
    "set": "; padding in each slot zero, each element at most once",
    "dict": "; padding in each slot zero, each key at most once",
}


class Collection:
    """A bounded list, set or dict, a struct of its `length`, padding and `items[capacity]`.

    An item of a list or set is the element itself when the element is one C member that fills
    its slot. Otherwise, and for a dict, each item is a struct padded to the slot size: `value`
    for a list or set, `key` and `value` for a dict.
    """

    def declare(self, t: TypeDesc, name: str, ctx: Context) -> list[str]:
        """Return the member of the collection `t`, defining its struct the first time.

        Raises
        ------
        ValueError
            If `t` is a plain list, set or dict, or its elements hold a collection at any depth.
        """
        self.refuse(t, ctx)
        cname = known(t, ctx)
        if cname is None:
            cname = ctx.name(f"{ctx.scope}_{name}")
            self.define(t, cname, ctx)
        return [f"struct {cname} {name};"]

    def refuse(self, t: TypeDesc, ctx: Context) -> None:
        if not t.extra["bounded"]:
            raise ValueError(
                f"{ctx.where}: a plain {t.kind} is not supported in a generated header;"
                f" declare it as {BOUNDED_NAMES[t.kind]}"
            )
        for m in t.members:
            if (inner := collection_in(m.type)) is not None:
                raise ValueError(
                    f"{ctx.where}: a {inner} inside a {t.kind} element is not supported"
                    " in a generated header"
                )

    def define(self, t: TypeDesc, cname: str, ctx: Context) -> None:
        slots, stride = slots_of(t)
        note = f"offset {slots}"
        if bare(t):
            element = t.members[0].type
            outer, ctx.scope = ctx.scope, cname
            declared = ctx.emitter(element).declare(element, "items", ctx)
            ctx.scope = outer
            first, _, kind_note = declared[0].partition(" /* ")
            items = bare_items(first, t.capacity)
            if kind_note:
                note += f"; {kind_note.removesuffix(' */')}"
        else:
            item = ctx.name(f"{cname}_item")
            ctx.define(item, slot_members(t), stride, "")
            items = f"struct {item} items[{t.capacity}];"
        lines = [f"struct {cname} {{", "    uint32_t length; /* offset 0 */"]
        if slots > 4:
            lines.append(f"    {ctx.pad(slots - 4)} /* offset 4 */")
        lines.append(f"    {items} /* {note}{NOTES.get(t.kind, '')} */")
        end = slots + t.capacity * stride
        if t.size > end:
            lines.append(
                f"    {ctx.pad(t.size - end)} /* offset {end} to the size, {t.size} */"
            )
        lines.append("};")
        ctx.structs.append("\n".join(lines))
        ctx.asserts.append(
            f"SHAREDBOX_LAYOUT_ASSERT(offsetof(struct {cname}, items) == {slots});"
        )
        ctx.asserts.append(
            f"SHAREDBOX_LAYOUT_ASSERT(sizeof(struct {cname}) == {t.size});"
        )
        ctx.assert_alignment(cname, slot_members(t), 4)
        ctx.defined.add(cname)
        ctx.known.append((t, cname))

    def invalid(self, t: TypeDesc, expr: str, ctx: Context) -> list[str]:
        conditions = [
            condition
            for m in slot_members(t)
            for condition in ctx.emitter(m.type).invalid(
                m.type, "v->items[i]" if bare(t) else f"v->items[i].{m.name}", ctx
            )
        ]
        if not conditions:
            return [f"{expr}.length > {t.capacity}"]
        cname = known(t, ctx)
        function = f"{cname}_invalid"
        if function not in ctx.defined:
            ctx.defined.add(function)
            ctx.declared.add(function)
            ctx.structs.append(
                f"static inline int {function}(const struct {cname} *v) {{\n"
                "    uint32_t i;\n"
                f"    if (v->length > {t.capacity}) return 1;\n"
                "    for (i = 0; i < v->length; ++i)\n"
                f"        if ({' || '.join(conditions)}) return 1;\n"
                "    return 0;\n"
                "}"
            )
        return [f"{function}(&{expr})"]

    def constants(self, t: TypeDesc, prefix: str, ctx: Context) -> list[str]:
        return [
            f"#define {prefix}_CAPACITY {t.capacity}",
            *(
                line
                for m in slot_members(t)
                for line in ctx.emitter(m.type).constants(
                    m.type, f"{prefix}_{m.name.upper()}", ctx
                )
            ),
        ]

    def cpp(self, t: TypeDesc, path: str, ctx: Context) -> list[str]:
        cap = t.capacity
        lines = ctx.view(
            path,
            "The items of {m} in use, at most its capacity.",
            f"std::span({{v}}.items, {{v}}.length < {cap} ? std::size_t({{v}}.length) : std::size_t({cap}))",
        )
        if t.kind in OPERATIONS:
            lines.extend(helpers(t, path, ctx))
        return lines


@dataclass(frozen=True)
class Operation:
    """One wrapper of a library helper: the helper it calls and what it takes and returns."""

    name: str
    """The wrapper's name before the member's, such as `add`."""
    helper: str
    result: str
    """The C++ type the wrapper and the helper return."""
    changes: bool
    """Whether the wrapper takes the struct by non-const reference, since the helper changes its bytes."""
    refused: str
    """The C++ value returned when a `str` or `bytes` argument is longer than its capacity."""
    arguments: int
    """How many of the member's slot parts, the element, or the key and the value, the wrapper takes."""
    comment: str


RANGE = "sharedbox::unexpected(sharedbox::status::range)"
OPERATIONS: dict[str, tuple[Operation, ...]] = {
    "set": (
        Operation(
            "add",
            "set_add",
            "sharedbox::result<bool>",
            True,
            RANGE,
            1,
            "Adds element to the set {m} of value as sharedbox::set_add does: true if it was stored,"
            " false if an equal element was. Call it on the record that update passes.",
        ),
        Operation(
            "contains",
            "set_contains",
            "sharedbox::result<bool>",
            False,
            "false",
            1,
            "Whether the set {m} of value holds an element equal to element.",
        ),
        Operation(
            "erase",
            "set_erase",
            "sharedbox::result<bool>",
            True,
            "false",
            1,
            "Removes the element equal to element from the set {m} of value, which is false if none"
            " was stored. Call it on the record that update passes.",
        ),
    ),
    "dict": (
        Operation(
            "put",
            "dict_put",
            "sharedbox::result<void>",
            True,
            RANGE,
            2,
            "Stores mapped under key in the dict {m} of value as sharedbox::dict_put does, replacing"
            " the value of an equal key. Call it on the record that update passes.",
        ),
        Operation(
            "find",
            "dict_find",
            "sharedbox::result<std::optional<std::size_t>>",
            False,
            "std::optional<std::size_t>()",
            1,
            "The slot of the key equal to key in the dict {m} of value, or an empty optional if"
            " none is stored.",
        ),
        Operation(
            "erase",
            "dict_erase",
            "sharedbox::result<bool>",
            True,
            "false",
            1,
            "Removes the key equal to key, and its value, from the dict {m} of value, which is false"
            " if none was stored. Call it on the record that update passes.",
        ),
    ),
}
"""The wrappers of each collection kind that has library helpers."""


def parameter(t: TypeDesc, m: MemberDesc, member: str, name: str) -> str:
    """Return the C++ parameter `name` that takes the slot part `m` of the collection `t`, a member of `value` at `member`.

    A `str` or `bytes` is a `std::string_view`, since its stored form is two members. Any other part
    takes the C++ type of the member that holds it, which the `decltype` finds.
    """
    if m.type.kind in ("str", "bytes"):
        return f"std::string_view {name}"
    item = "items[0]" if bare(t) else f"items[0].{m.name}"
    return f"const std::remove_cvref_t<decltype(value.{member}.{item})> &{name}"


def helpers(t: TypeDesc, path: str, ctx: Context) -> list[str]:
    """Return the C++ wrappers of the set or dict helpers of the library for the member at `path`.

    Each wrapper is named after the operation and the member, as `add_ids`, takes the handle or
    stream and the struct, then the parts of the slot to look for, and passes the member's bytes
    and its `type_view` to the helper. Where an optional or a union holds the member, it returns
    `status::range` unless that optional or union selects it.
    """
    struct, member, named = ctx.named(path)
    suffix = named.replace(".", "_")
    parts = slot_members(t)
    names = ("element",) if t.kind == "set" else ("key", "mapped")
    selects = " && ".join(condition for condition, _, _ in ctx.selected)
    lines: list[str] = []
    for op in OPERATIONS[t.kind]:
        function = f"{op.name}_{suffix}"
        ctx.claim(f"the C++ function {function} of struct {struct}", ctx.where)
        ctx.functions.add(function)
        ctx.declared.add(function)
        used = list(zip(parts, names, strict=True))[: op.arguments]
        const = "" if op.changes else "const "
        parameters = [
            ctx.owner,
            f"{const}struct {struct} &value",
            *(parameter(t, m, member, name) for m, name in used),
        ]
        comment = op.comment.format(m=named)
        if selects:
            comment += " status::range if the optional or union that holds it does not select it."
        lines.extend(f"// {line}" for line in wrap(comment))
        lines.extend(aligned(f"inline {op.result} {function}(", parameters, ") {"))
        if selects:
            lines.extend([f"    if (!({selects}))", f"        return {RANGE};"])
        spans = []
        for m, name in used:
            if m.type.kind in ("str", "bytes"):
                lines.extend(
                    [
                        f"    const auto {name}_bytes = sharedbox::text_bytes<{m.type.capacity}>({name});",
                        f"    if (!{name}_bytes)",
                        f"        return {op.refused};",
                    ]
                )
                spans.append(f"std::span<const std::byte>(*{name}_bytes)")
            else:
                spans.append(f"std::as_bytes(std::span{{&{name}, std::size_t{{1}}}})")
        cast = "as_writable_bytes" if op.changes else "as_bytes"
        field = f"std::{cast}(std::span{{&value.{member}, std::size_t{{1}}}})"
        call = f"    return sharedbox::{op.helper}("
        lines.extend(aligned(call, [field, ctx.route, *spans], ");"))
        lines.append("}")
    return lines


def aligned(head: str, items: Sequence[str], tail: str) -> list[str]:
    """Return `head` and `items`, one item to a line, each below the first, with `tail` after the last."""
    pad = " " * len(head)
    lines = [f"{pad if i else head}{item}," for i, item in enumerate(items)]
    lines[-1] = lines[-1].removesuffix(",") + tail
    return lines


def wrap(text: str, width: int = 100) -> list[str]:
    """Return `text` as lines of at most `width` characters, less the comment marker, broken at spaces."""
    return textwrap.wrap(text, width - 3)


class Timed:
    """A value with its timestamp in ns, a struct of the value and `timestamp_ns`.

    A write that stores `SBX_TIMED_MARK` as the timestamp replaces it by the time of the write.
    """

    def declare(self, t: TypeDesc, name: str, ctx: Context) -> list[str]:
        offset = t.extra["timestamp_offset"]
        assert isinstance(offset, int)
        parts = TypeDesc(
            t.kind,
            t.code,
            t.size,
            t.alignment,
            members=(
                MemberDesc("value", 0, t.members[0].type),
                MemberDesc("timestamp_ns", offset, INT64),
            ),
        )
        return [f"struct {ctx.struct(parts, f'{ctx.scope}_{name}')} {name};"]

    def invalid(self, t: TypeDesc, expr: str, ctx: Context) -> list[str]:
        value = t.members[0].type
        return ctx.emitter(value).invalid(value, f"{expr}.value", ctx)

    def constants(self, t: TypeDesc, prefix: str, ctx: Context) -> list[str]:
        value = t.members[0].type
        return ctx.emitter(value).constants(value, f"{prefix}_VALUE", ctx)

    def cpp(self, t: TypeDesc, path: str, ctx: Context) -> list[str]:
        value = t.members[0].type
        with ctx.inside(0):
            return ctx.emitter(value).cpp(value, f"{path}.value", ctx)


def written(t: TypeDesc, offset: int, expr: str) -> str:
    """Return the C++ span of the bytes in use of the collection at `offset` of the record, which a box write sends."""
    slots, stride = slots_of(t)
    return (
        f"bytes.subspan({offset}, {slots} + std::size_t{{{expr}.length < {t.capacity} ? {expr}.length"
        f" : {t.capacity}}} * {stride})"
    )


COLLECTION = Collection()
TIMED = Timed()
