"""C forms of the choice kinds: enums, literals, flags, optionals and unions."""

from __future__ import annotations

import enum
import re
from collections.abc import Sequence
from typing import TYPE_CHECKING

if TYPE_CHECKING:
    from ._c import Context
    from ._describe import MemberDesc, TypeDesc


class Positions:
    """An enum or a literal: the `uint16_t` position of the value among the declared ones."""

    def declare(self, t: TypeDesc, name: str, ctx: Context) -> list[str]:
        return [f"uint16_t {name};"]

    def invalid(self, t: TypeDesc, expr: str, ctx: Context) -> list[str]:
        return [f"{expr} >= {len(choices(t))}"]

    def constants(self, t: TypeDesc, prefix: str, ctx: Context) -> list[str]:
        values = choices(t)
        if t.kind == "enum":
            return [
                f"#define {prefix}_{name.upper()} {i}"
                for i, name in enumerate(unique(values))
            ]
        names = unique([literal_name(value) for value in values])
        return [
            f"#define {prefix}_{name.upper()} {i} /* {repr(value).replace('*/', '* /')} */"
            for i, (name, value) in enumerate(zip(names, values, strict=True))
        ]

    def cpp(self, t: TypeDesc, path: str, ctx: Context) -> list[str]:
        return []


class Flag:
    """A flag: its `uint64_t` bits, with each declared member's bits a constant.

    Bits no member declares are refused only for a class with the STRICT boundary,
    the one class whose read raises on them.
    """

    def declare(self, t: TypeDesc, name: str, ctx: Context) -> list[str]:
        return [f"uint64_t {name};"]

    def invalid(self, t: TypeDesc, expr: str, ctx: Context) -> list[str]:
        if not t.extra["strict"]:
            return []
        declared = 0
        for _, bits in flag_bits(t):
            declared |= bits
        return [f"({expr} & ~UINT64_C(0x{declared:x})) != 0"]

    def constants(self, t: TypeDesc, prefix: str, ctx: Context) -> list[str]:
        members = flag_bits(t)
        names = unique([name for name, _ in members])
        return [
            f"#define {prefix}_{name.upper()} UINT64_C(0x{bits:x})"
            for name, (_, bits) in zip(names, members, strict=True)
        ]

    def cpp(self, t: TypeDesc, path: str, ctx: Context) -> list[str]:
        return []


class Choice:
    """An optional or a union: a presence byte or tag, padding, then the value, in a struct of its own.

    In C++ the struct has `value()` for an optional and `as_<member>()` for each union member,
    each returning a pointer to the value, or `nullptr` when the presence byte or the tag does
    not select it. A union member that takes several C members, such as a str's length and
    characters, sits in a named struct whose members are named after `data`.
    """

    def declare(self, t: TypeDesc, name: str, ctx: Context) -> list[str]:
        return [f"struct {choice_struct(t, f'{ctx.scope}_{name}', ctx)} {name};"]

    def invalid(self, t: TypeDesc, expr: str, ctx: Context) -> list[str]:
        head = head_of(t)
        bound = "> 1" if t.kind == "optional" else f">= {len(t.members)}"
        found = [f"{expr}.{head} {bound}"]
        for i, (name, m) in enumerate(
            zip(member_names(t, ctx), t.members, strict=True)
        ):
            inner = f"{expr}.{name}.data" if wrapped(t, m, ctx) else f"{expr}.{name}"
            if conditions := ctx.emitter(m.type).invalid(m.type, inner, ctx):
                found.append(
                    f"({expr}.{head} == {selector(t, i)} && ({' || '.join(conditions)}))"
                )
        return found

    def constants(self, t: TypeDesc, prefix: str, ctx: Context) -> list[str]:
        if t.kind == "optional":
            inner = t.members[0].type
            return ctx.emitter(inner).constants(inner, prefix, ctx)
        lines = []
        for i, (name, m) in enumerate(
            zip(member_names(t, ctx), t.members, strict=True)
        ):
            tag = f"{prefix}_{name.upper()}"
            lines.append(f"#define {tag} {i}")
            lines.extend(ctx.emitter(m.type).constants(m.type, tag, ctx))
        return lines

    def cpp(self, t: TypeDesc, path: str, ctx: Context) -> list[str]:
        struct, member = path.split(".", 1)
        head = head_of(t)
        found = []
        for i, (name, m) in enumerate(
            zip(member_names(t, ctx), t.members, strict=True)
        ):
            inner, outer = f"{member}.{name}", member
            if t.kind == "union":
                outer = inner
                if wrapped(t, m, ctx):
                    inner = f"{inner}.data"
            condition = f"value.{member}.{head} == {selector(t, i)}"
            ctx.selected.append((condition, inner, outer))
            found.extend(ctx.emitter(m.type).cpp(m.type, f"{struct}.{inner}", ctx))
            ctx.selected.pop()
        return found


def choice_struct(t: TypeDesc, hint: str, ctx: Context) -> str:
    """Define the struct of the optional or union `t` unless an equal one exists, and return its C name."""
    cname = next((c for known, c in ctx.known if known == t), None)
    if cname is None:
        cname = ctx.name(hint)
        ctx.known.append((t, cname))
    if cname in ctx.defined:
        return cname
    ctx.defined.add(cname)
    outer, ctx.scope = ctx.scope, cname
    head = head_of(t)
    start = t.members[0].offset
    lines = [f"struct {cname} {{", f"    uint8_t {head}; /* offset 0 */"]
    if start > 1:
        lines.append(f"    {ctx.pad(start - 1)} /* offset 1 */")
    ctx.asserts.append(
        f"SHAREDBOX_LAYOUT_ASSERT(offsetof(struct {cname}, {head}) == 0);"
    )
    union = t.kind == "union"
    indent = "        " if union else "    "
    body: list[str] = []
    accessors: list[str] = []
    for i, (name, m) in enumerate(zip(member_names(t, ctx), t.members, strict=True)):
        declared = ctx.emitter(m.type).declare(m.type, name, ctx)
        note = f"offset {m.offset}" + (
            f", {m.type.label}" if union and m.type.label else ""
        )
        first, _, kind_note = declared[0].partition(" /* ")
        if kind_note:
            note += f"; {kind_note.removesuffix(' */')}"
        if wrapped(t, m, ctx):
            body.append(f"{indent}struct {{ /* {note} */")
            inner = ctx.emitter(m.type).declare(m.type, "data", ctx)
            body.extend(f"{indent}    {line}" for line in inner)
            body.append(f"{indent}}} {name};")
            first = f"{name};"
        else:
            body.append(f"{indent}{first} /* {note} */")
            body.extend(f"{indent}{line}" for line in declared[1:])
        member = re.search(r"(\w+)(?:\[\d+\])*;$", first)
        assert member is not None, first
        ctx.asserts.append(
            f"SHAREDBOX_LAYOUT_ASSERT(offsetof(struct {cname}, {member[1]}) == {m.offset});"
        )
        function = f"as_{name}" if union else "value"
        returned = f"{head} == {selector(t, i)} ? &{name} : nullptr"
        accessors.append(f"    auto *{function}() {{ return {returned}; }}")
        accessors.append(f"    const auto *{function}() const {{ return {returned}; }}")
    end = start + max(m.type.size for m in t.members)
    if union:
        # A pad over the whole value area fixes the union's size, which C would otherwise round
        # past the stored size when a member such as a str ends short of its alignment.
        area = f"{ctx.pad(t.size - start)} /* offset {start} to the size, {t.size} */"
        lines.extend(["    union {", *body, f"{indent}{area}", "    };"])
    else:
        lines.extend(body)
    if not union and t.size > end:
        lines.append(
            f"    {ctx.pad(t.size - end)} /* offset {end} to the size, {t.size} */"
        )
    lines.extend(["#ifdef __cplusplus", *accessors, "#endif", "};"])
    ctx.structs.append("\n".join(lines))
    ctx.asserts.append(f"SHAREDBOX_LAYOUT_ASSERT(sizeof(struct {cname}) == {t.size});")
    ctx.assert_alignment(cname, t.members)
    ctx.scope = outer
    return cname


def wrapped(t: TypeDesc, m: MemberDesc, ctx: Context) -> bool:
    """Whether union member `m` takes several C members, so it sits in a named struct of its own."""
    return (
        t.kind == "union" and len(ctx.emitter(m.type).declare(m.type, "data", ctx)) > 1
    )


def head_of(t: TypeDesc) -> str:
    return "present" if t.kind == "optional" else "tag"


def selector(t: TypeDesc, i: int) -> int:
    """Return the presence byte or tag that selects member `i` of the optional or union `t`."""
    return 1 if t.kind == "optional" else i


def member_names(t: TypeDesc, ctx: Context) -> list[str]:
    """Return the C name of an optional's value, `data`, or of each union member, after its type."""
    if t.kind == "optional":
        return ["data"]
    return unique(
        [ctx.clean(m.type.label, i) for i, m in enumerate(t.members)], taken={"TAG"}
    )


def choices(t: TypeDesc) -> tuple[object, ...]:
    found = t.extra["names" if t.kind == "enum" else "values"]
    assert isinstance(found, tuple)
    return found


def flag_bits(t: TypeDesc) -> tuple[tuple[str, int], ...]:
    found = t.extra["bits"]
    assert isinstance(found, tuple)
    return found


def literal_name(value: object) -> str:
    """Return the text a literal value's constant is named after: a str, an enum member's name, or a repr."""
    match value:
        case enum.Enum():
            return value.name
        case str():
            return value
        case bytes():
            return ""
        case _:
            return repr(value)


def unique(
    names: Sequence[object], taken: set[str] | frozenset[str] = frozenset()
) -> list[str]:
    """Return `names` as text that differs from every other and from `taken` in upper case.

    A name that is not ASCII letters, digits and `_`, or whose upper case is taken, becomes
    `_<position>`.
    """
    seen = set(taken)
    found = []
    for i, name in enumerate(names):
        text = str(name)
        if not re.fullmatch(r"\w+", text, re.ASCII) or text.upper() in seen:
            text = f"_{i}"
        seen.add(text.upper())
        found.append(text)
    return found


POSITIONS = Positions()
FLAG = Flag()
CHOICE = Choice()
