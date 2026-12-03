"""C forms of the choice kinds: enums, literals, flags, optionals and unions."""

from __future__ import annotations

import enum
import re
from collections.abc import Callable, Sequence
from typing import TYPE_CHECKING

if TYPE_CHECKING:
    from ._c import Context
    from ._describe import MemberDesc, TypeDesc


class Positions:
    """An enum or a literal: the position of the value among the declared ones, as a native enum of `uint16_t`.

    In C++ the type is an `enum class`; in C it is a `uint16_t` with the enumerators as constants. A Python
    enum class is one type however many members use it, and a literal has a type of its own.
    """

    def declare(self, t: TypeDesc, name: str, ctx: Context) -> list[str]:
        return [f"{native_enum(t, name, ctx)} {name};"]

    def invalid(self, t: TypeDesc, expr: str, ctx: Context) -> list[str]:
        return [f"(uint16_t)({expr}) >= {len(choices(t))}"]

    def constants(self, t: TypeDesc, prefix: str, ctx: Context) -> list[str]:
        return []

    def cpp(self, t: TypeDesc, path: str, ctx: Context) -> list[str]:
        return []


class Flag:
    """A flag: its `uint64_t` bits, with each member's bits a constant, a member of several bits included.

    `validate` refuses every bit no member declares.
    """

    def declare(self, t: TypeDesc, name: str, ctx: Context) -> list[str]:
        """Return the `uint64_t` member of the flag `t`.

        Raises
        ------
        ValueError
            If a member's value is negative or above 2**64 - 1, which a constant cannot hold.
        """
        for member, bits in flag_bits(t):
            if not 0 <= bits < 1 << 64:
                raise ValueError(
                    f"{ctx.where}: Flag {t.label}.{member} has the value {bits}, outside"
                    " 0 to 2**64 - 1; a header cannot hold it"
                )
        return [f"uint64_t {name};"]

    def invalid(self, t: TypeDesc, expr: str, ctx: Context) -> list[str]:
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
    not select it. An optional's value or a union member that takes several C members, such as a
    str's length and characters, sits in a named struct whose members are named after `data`.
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
            with ctx.inside(i):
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
    # The named struct of a str or bytes ends at the stored size through its own tail padding.
    if not union and t.size > end and not wrapped(t, t.members[0], ctx):
        lines.append(
            f"    {ctx.pad(t.size - end)} /* offset {end} to the size, {t.size} */"
        )
    lines.extend(["#ifdef __cplusplus", *accessors, "#endif", "};"])
    ctx.structs.append("\n".join(lines))
    ctx.asserts.append(f"SHAREDBOX_LAYOUT_ASSERT(sizeof(struct {cname}) == {t.size});")
    ctx.assert_alignment(cname, t.members)
    ctx.scope = outer
    return cname


def native_enum(t: TypeDesc, name: str, ctx: Context) -> str:
    """Define the native enum of the enum or literal `t`, the type of member `name`, once, and return its C name.

    An enum class takes its class's name, a literal the name of the struct being written and `name`. The
    definition goes before the struct that first uses it.

    Raises
    ------
    ValueError
        If `t` is an integer enum or a literal of integers whose values are not 0, 1, ...; if the
        type has the name of the member that holds it, which C++ rejects; or if another type or
        struct takes its name or one of its constants.
    """
    refuse_other_numbers(t, ctx)
    cname = next((c for known, c in ctx.known if known == t), None)
    first = cname is None
    if cname is None:
        cname = enum_name(t, name, ctx)
    if cname == name:
        raise ValueError(
            f"{ctx.where}: the enum {cname} has the name of the member that holds it, which C++"
            " rejects; rename the class or the field"
        )
    if first:
        ctx.structs.append(enum_text(t, cname, ctx))
    return cname


def enum_name(t: TypeDesc, name: str, ctx: Context) -> str:
    """Return the C name of the enum or literal `t`, the type of member `name`, and take it."""
    if t.kind != "enum":
        return ctx.name(f"{ctx.scope}_{name}")
    cname = ctx.clean(t.label, 0)
    ctx.claim(f"the type {cname}", ctx.where)
    if cname in ctx.taken:
        raise ValueError(
            f"{ctx.where}: the enum {cname} has the name of a struct or function of the header;"
            " rename it"
        )
    ctx.taken.add(cname)
    ctx.known.append((t, cname))
    return cname


def enum_text(t: TypeDesc, cname: str, ctx: Context) -> str:
    """Return the C++ `enum class` and the C `typedef` and constants of the enum or literal `t`, named `cname`."""
    names = enumerators(t, ctx, ctx.member)
    constants = [f"{cname.upper()}_{n.upper()}" for n in enumerators(t, ctx, ctx.clean)]
    for constant in constants:
        ctx.claim(f"the macro {constant}", ctx.where)
    if t.kind == "enum":
        values = t.extra["values"]
        assert isinstance(values, tuple)
        notes = [
            f"{t.label}.{member} = {value!r}"
            for member, value in zip(choices(t), values, strict=True)
        ]
    else:
        notes = [repr(value) for value in choices(t)]
    lines = ["#ifdef __cplusplus", f"enum class {cname} : std::uint16_t {{"]
    lines.extend(
        f"    {n} = {i}, /* {note.replace('*/', '* /')} */"
        for i, (n, note) in enumerate(zip(names, notes, strict=True))
    )
    lines.extend(
        [
            "};",
            "#else",
            f"typedef uint16_t {cname};",
            "enum { "
            + ", ".join(f"{c} = {i}" for i, c in enumerate(constants))
            + " };",
            "#endif",
        ]
    )
    return "\n".join(lines)


def refuse_other_numbers(t: TypeDesc, ctx: Context) -> None:
    """Refuse an integer enum or a literal of integers whose values are not 0, 1, ... in order.

    Raises
    ------
    ValueError
        If the values differ from 0, 1, ..., n - 1.
    """
    numbers = integers(t)
    if numbers is None or numbers == tuple(range(len(numbers))):
        return
    found = ", ".join(map(str, numbers))
    needs = ", ".join(map(str, range(len(numbers))))
    what = f"IntEnum {t.label}" if t.kind == "enum" else "Literal"
    counts = (
        " (auto() counts from 1)"
        if t.kind == "enum" and numbers == tuple(range(1, len(numbers) + 1))
        else ""
    )
    raise ValueError(
        f"{ctx.where}: {what} has values {found} where the header needs {needs};"
        f" number the members from 0 in order, or declare it as Enum{counts}"
    )


def integers(t: TypeDesc) -> tuple[int, ...] | None:
    """Return the integers a class mixing `int` into `Enum`, or a literal of integers, stands for, or `None`."""
    if t.kind == "enum":
        found = t.extra.get("numbers")
        assert found is None or isinstance(found, tuple)
        return found
    values = choices(t)
    numbers = [int(value) for value in values if isinstance(value, int)]
    return tuple(numbers) if len(numbers) == len(values) else None


def enumerators(
    t: TypeDesc, ctx: Context, clean: Callable[[str, int], str]
) -> list[str]:
    """Return the name of each position of the enum or literal `t`: its member or value, cleaned by `clean`.

    `Context.member` gives the C++ enumerators. `Context.clean` gives the C constants, whose
    prefix already keeps them from being a macro.
    """
    values = choices(t)
    names = [
        str(value) if t.kind == "enum" else literal_name(value) for value in values
    ]
    return unique([clean(name, i) for i, name in enumerate(names)])


def wrapped(t: TypeDesc, m: MemberDesc, ctx: Context) -> bool:
    """Whether the value `m` of the optional or union `t` takes several C members, so it sits in a named struct of its own.

    Only a `str` or `bytes` does; the test reads the kind, because declaring a member can define a type.
    """
    return t.kind in ("optional", "union") and m.type.kind in ("str", "bytes")


def head_of(t: TypeDesc) -> str:
    return "present" if t.kind == "optional" else "tag"


def selector(t: TypeDesc, i: int) -> int:
    """Return the presence byte or tag that selects member `i` of the optional or union `t`."""
    return 1 if t.kind == "optional" else i


def member_names(t: TypeDesc, ctx: Context) -> list[str]:
    """Return the C name of an optional's value, `data`, or of each union member, after its type in snake case."""
    if t.kind == "optional":
        return ["data"]
    return unique(
        [ctx.union_member(m.type.label, i) for i, m in enumerate(t.members)],
        taken={"TAG"},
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
    `_<position>`, or `_<position>_<k>` with the least `k` from 1 that is free.
    """
    seen = set(taken)
    found = []
    for i, name in enumerate(names):
        text = str(name)
        if not re.fullmatch(r"\w+", text, re.ASCII) or text.upper() in seen:
            text, k = f"_{i}", 0
            while text.upper() in seen:
                k += 1
                text = f"_{i}_{k}"
        seen.add(text.upper())
        found.append(text)
    return found


POSITIONS = Positions()
FLAG = Flag()
CHOICE = Choice()
