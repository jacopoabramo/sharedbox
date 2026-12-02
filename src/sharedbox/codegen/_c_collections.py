"""C forms of the collection kinds, lists, sets and dicts, and of `Timed` values."""

from __future__ import annotations

import re
from typing import TYPE_CHECKING

from .._types import CODES
from ._describe import BOUNDED_NAMES, MemberDesc, TypeDesc

if TYPE_CHECKING:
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
        return ctx.view(
            path,
            "The items of {m} in use, at most its capacity.",
            f"std::span({{v}}.items, {{v}}.length < {cap} ? std::size_t({{v}}.length) : std::size_t({cap}))",
        )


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
