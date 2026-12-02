"""C forms of the collection kinds: lists, sets, dicts and arrays up to a maximum shape."""

from __future__ import annotations

import math
import re
from typing import TYPE_CHECKING

from ._c_scalars import ELEMENTS, dims_of
from ._describe import MemberDesc

if TYPE_CHECKING:
    from ._c import Context
    from ._describe import TypeDesc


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


NOTES = {
    "set": "; padding in each slot zero, each element at most once",
    "dict": "; padding in each slot zero, each key at most once",
}


class Collection:
    """A list, set or dict, a struct of its `length`, padding and `items[capacity]`.

    An item of a list or set is the element itself when the element is one C member that fills
    its slot. Otherwise, and for a dict, each item is a struct padded to the slot size: `value`
    for a list or set, `key` and `value` for a dict.
    """

    def declare(self, t: TypeDesc, name: str, ctx: Context) -> list[str]:
        cname = known(t, ctx)
        if cname is None:
            cname = ctx.name(f"{ctx.scope}_{name}")
            self.define(t, cname, ctx)
        return [f"struct {cname} {name};"]

    def define(self, t: TypeDesc, cname: str, ctx: Context) -> None:
        slots, stride = slots_of(t)
        note = f"offset {slots}"
        if bare(t):
            element = t.members[0].type
            outer, ctx.scope = ctx.scope, cname
            declared = ctx.emitter(element).declare(element, "items", ctx)
            ctx.scope = outer
            first, _, kind_note = declared[0].partition(" /* ")
            items = re.sub(r"\bitems\b", f"items[{t.capacity}]", first, count=1)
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
                    m.type, prefix if bare(t) else f"{prefix}_{m.name.upper()}", ctx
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


class MaxArray:
    """An array up to a maximum shape: the stored shape in `shape[8]`, then room for the most elements."""

    def declare(self, t: TypeDesc, name: str, ctx: Context) -> list[str]:
        cname = known(t, ctx)
        if cname is None:
            cname = ctx.name(f"{ctx.scope}_{name}")
            count = math.prod(dims_of(t))
            element = ELEMENTS[str(t.extra["dtype"])]
            ctx.structs.append(
                f"struct {cname} {{\n"
                "    uint64_t shape[8]; /* offset 0; the stored dimensions, then zeros */\n"
                f"    {element} data[{count}]; /* offset 64; the elements of the stored shape in C order;"
                " a write is 64 bytes plus the elements in use */\n"
                "};"
            )
            ctx.asserts.append(
                f"SHAREDBOX_LAYOUT_ASSERT(offsetof(struct {cname}, data) == 64);"
            )
            ctx.asserts.append(
                f"SHAREDBOX_LAYOUT_ASSERT(sizeof(struct {cname}) == {t.size});"
            )
            ctx.defined.add(cname)
            ctx.known.append((t, cname))
        return [f"struct {cname} {name};"]

    def invalid(self, t: TypeDesc, expr: str, ctx: Context) -> list[str]:
        return [f"{expr}.shape[{i}] > {d}" for i, d in enumerate(dims_of(t))]

    def constants(self, t: TypeDesc, prefix: str, ctx: Context) -> list[str]:
        return [f"#define {prefix}_MAX_DIM{i} {d}" for i, d in enumerate(dims_of(t))]

    def cpp(self, t: TypeDesc, path: str, ctx: Context) -> list[str]:
        return ctx.view(
            path,
            "The elements of {m} for its stored shape, each dimension at most its maximum.",
            f"std::span({{v}}.data, {used_elements(t, '{v}')})",
        )


def used_elements(t: TypeDesc, expr: str) -> str:
    """Return the C++ count of the elements the max_array at `expr` holds, each dimension clamped to its maximum."""
    return " * ".join(
        f"static_cast<std::size_t>({expr}.shape[{i}] < {d} ? {expr}.shape[{i}] : {d})"
        for i, d in enumerate(dims_of(t))
    )


def written(t: TypeDesc, offset: int, expr: str) -> str:
    """Return the C++ span of the bytes in use of the value at `offset` of the record, which a box write sends."""
    if t.kind == "max_array":
        return f"bytes.subspan({offset}, 64 + {used_elements(t, expr)} * sizeof {expr}.data[0])"
    slots, stride = slots_of(t)
    return (
        f"bytes.subspan({offset}, {slots} + std::size_t{{{expr}.length < {t.capacity} ? {expr}.length"
        f" : {t.capacity}}} * {stride})"
    )


COLLECTION = Collection()
MAX_ARRAY = MaxArray()
