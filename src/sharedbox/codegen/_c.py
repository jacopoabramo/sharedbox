"""Write a C and C++ header from descriptions of box classes and stream item types."""

from __future__ import annotations

import contextlib
import re
from collections.abc import Callable, Generator, Iterable, Sequence
from pathlib import PurePath
from typing import Protocol

from .._arrays import DLPACK
from .._types import PREFIXED, round_up
from . import _c_choices as choices
from . import _c_collections as collections
from . import _c_encoded as encoded
from . import _c_scalars as scalars
from ._describe import BoxDesc, ItemDesc, MemberDesc, TypeDesc

KEYWORDS = frozenset(
    [
        "alignas",
        "alignof",
        "and",
        "and_eq",
        "asm",
        "auto",
        "bitand",
        "bitor",
        "bool",
        "break",
        "case",
        "catch",
        "char",
        "char8_t",
        "char16_t",
        "char32_t",
        "class",
        "compl",
        "concept",
        "const",
        "consteval",
        "constexpr",
        "constinit",
        "const_cast",
        "continue",
        "co_await",
        "co_return",
        "co_yield",
        "decltype",
        "default",
        "delete",
        "do",
        "double",
        "dynamic_cast",
        "else",
        "enum",
        "explicit",
        "export",
        "extern",
        "false",
        "float",
        "for",
        "friend",
        "goto",
        "if",
        "inline",
        "int",
        "long",
        "mutable",
        "namespace",
        "new",
        "noexcept",
        "not",
        "not_eq",
        "nullptr",
        "operator",
        "or",
        "or_eq",
        "private",
        "protected",
        "public",
        "register",
        "reinterpret_cast",
        "requires",
        "restrict",
        "return",
        "short",
        "signed",
        "sizeof",
        "static",
        "static_assert",
        "static_cast",
        "struct",
        "switch",
        "template",
        "this",
        "thread_local",
        "throw",
        "true",
        "try",
        "typedef",
        "typeid",
        "typename",
        "typeof",
        "union",
        "unsigned",
        "using",
        "virtual",
        "void",
        "volatile",
        "wchar_t",
        "while",
        "xor",
        "xor_eq",
    ]
)
"""Words a C or C++ compiler reserves, which a name in the header must not be."""

MACROS = frozenset(
    [
        "ERROR",
        "DELETE",
        "IN",
        "OUT",
        "OPTIONAL",
        "IGNORE",
        "CONST",
        "VOID",
        "TRUE",
        "FALSE",
        "NULL",
        "EOF",
        "None",
        "True",
        "False",
        "Bool",
        "Status",
        "Success",
        "near",
        "far",
        "pascal",
        "cdecl",
        "small",
        "interface",
    ]
)
"""Names the Windows and X11 headers define as macros, which a member or enumerator must not be."""

FUNCTIONS = frozenset(
    ["check", "read", "write", "update", "record_values", "lengths_fit"]
)
"""Names of the C++ functions every header declares, which no struct of its namespace may take."""

GLOBALS = frozenset(
    [
        "sharedbox",
        "std",
        "sbx_bool",
        "sbx_bools_valid",
        "sbx_float16",
        "sbx_bfloat16",
        "sbx_datetime64",
        "sbx_utf8_valid",
        "SBX_NAT",
        "SBX_TIME_NAIVE",
        "SBX_TIME_FOLD",
        "SBX_TIMED_MARK",
    ]
)
"""Names the C++ part of a header uses at global scope, which its namespace must not be."""

TEXT_KINDS = frozenset(["str", "bytes"])
"""The prefixed kinds a header supports, whose write passes the bytes without their 4-byte length."""

ASSERT = """\
#ifndef SHAREDBOX_LAYOUT_ASSERT
#ifdef __cplusplus
#define SHAREDBOX_LAYOUT_ASSERT(condition) static_assert(condition, "layout changed")
#else
#define SHAREDBOX_LAYOUT_ASSERT(condition) _Static_assert(condition, "layout changed")
#endif
#endif"""

TEMPLATES = """// check<T> is true when the box or stream holds T laid out as this header has it; call it before read or write.
// A T this header does not define has no check or read, so naming one fails to compile.
template <class T> bool check(const sharedbox::handle &box) = delete;
template <class T> bool check(const sharedbox::stream &stream) = delete;
template <class T> sharedbox::result<T> read(const sharedbox::handle &box) = delete;"""

UPDATE = """// update<T> takes the write lock, copies the record into a T, calls change(T &), stores the fields and releases
// the lock, counting a write only on the fields whose bytes changed, and returns the stored value. It returns
// the error of begin_record_write, such as status::lock_timeout, when the lock is not taken within lock_timeout,
// and status::range when a text length is above its capacity or a value does not fit its field, leaving the
// record as it was. An exception from change propagates after the lock is released, with the record as it was.
// Call check<T> first.
template <class T, class F>
sharedbox::result<T> update(sharedbox::handle &box, F &&change,
                            sharedbox::seconds lock_timeout = sharedbox::seconds(5.0)) {
    return sharedbox::update_record<T>(box, [](const T &v) { return lengths_fit(v); },
                                       [](const T &v) { return record_values(v); }, std::forward<F>(change),
                                       lock_timeout);
}"""


class KindEmitter(Protocol):
    """Writes the C of one kind."""

    def declare(self, t: TypeDesc, name: str, ctx: Context) -> list[str]:
        """Return the member declarations of a value named `name`, `t.size` bytes in all."""
        ...

    def invalid(self, t: TypeDesc, expr: str, ctx: Context) -> list[str]:
        """Return C conditions, each true when the value at `expr` breaks a rule of the kind."""
        ...

    def constants(self, t: TypeDesc, prefix: str, ctx: Context) -> list[str]:
        """Return the `#define` lines of the kind, each name starting with `prefix`."""
        ...

    def cpp(self, t: TypeDesc, path: str, ctx: Context) -> list[str]:
        """Return C++ helper definitions for the member at `path`, the struct's name and its members joined by dots."""
        ...


EMITTERS: dict[str, KindEmitter] = {
    "bool": scalars.BOOL,
    "int": scalars.INT,
    "float": scalars.FLOAT,
    "complex": scalars.COMPLEX_SCALAR,
    "int8": scalars.INT8,
    "int16": scalars.INT16,
    "int32": scalars.INT32,
    "uint8": scalars.UINT8,
    "uint16": scalars.UINT16,
    "uint32": scalars.UINT32,
    "uint64": scalars.UINT64,
    "float16": scalars.FLOAT16,
    "float32": scalars.FLOAT32,
    "complex64": scalars.COMPLEX64_SCALAR,
    "datetime64": scalars.DATETIME64,
    "record": scalars.COMPOUND,
    "tuple": scalars.COMPOUND,
    "array": scalars.ARRAY,
    "str": encoded.TEXT,
    "bytes": encoded.TEXT,
    "date": encoded.DATE,
    "time": encoded.TIME,
    "datetime": encoded.DATETIME,
    "timedelta": encoded.TIMEDELTA,
    "uuid": encoded.UUID,
    "enum": choices.POSITIONS,
    "literal": choices.POSITIONS,
    "flag": choices.FLAG,
    "optional": choices.CHOICE,
    "union": choices.CHOICE,
    "list": collections.COLLECTION,
    "set": collections.COLLECTION,
    "dict": collections.COLLECTION,
    "timed": collections.TIMED,
}

WRITTEN: dict[str, Callable[[TypeDesc, int, str], str]] = {
    "str": encoded.written,
    "bytes": encoded.written,
    "list": collections.written,
    "set": collections.written,
    "dict": collections.written,
}
"""Kinds whose box write sends only the bytes in use.

Each maps to a function of the field's type, its offset in the record and the C++ expression of
its member, which returns the C++ span of `bytes`, the record's bytes, that the write sends.
"""


class Context:
    """What one header has written so far: its structs, their asserts and the names they took."""

    def __init__(self, reserved: Iterable[str] = ()) -> None:
        self.structs: list[str] = []
        self.asserts: list[str] = []
        self.known: list[tuple[TypeDesc, str]] = []
        self.defined: set[str] = set()
        self.taken: set[str] = {*FUNCTIONS, *reserved}
        self.declared: set[str] = set()
        """The names of the functions written for members, which the header's namespace may not take."""
        self.functions: set[str] = set()
        """The names of the set and dict wrappers written, which no struct or type may take."""
        self.constants: list[str] = []
        self.claimed: dict[str, tuple[str, str]] = {}
        """For each C name, said with where it lives, the Python name it stands for and its line."""
        self.pads = 0
        self.where = ""
        """The type and field being written, for the message of a refusal."""
        self.scope = ""
        """The C name of the struct being written."""
        self.selected: list[tuple[str, str, str]] = []
        """For each optional or union a C++ view is inside: the condition that selects the member,
        the member's C path and the path its view is named after."""
        self.owner = ""
        """The C++ parameter that takes the box or stream a wrapper reads the type from."""
        self.route = ""
        """The C++ expression of the `type_view` of the member being written."""

    @contextlib.contextmanager
    def inside(self, index: int) -> Generator[None, None, None]:
        """Move `route` to member `index` of the type it names, for the C++ of that member."""
        outer = self.route
        self.route = f"{outer}.member({index})"
        try:
            yield
        finally:
            self.route = outer

    def named(self, path: str) -> tuple[str, str, str]:
        """Return the struct, the member's C path and the member's Python-style path of `path`.

        The last is the path below the struct with each optional's or union's inner member left
        out, so it names the C++ functions of the member.
        """
        struct, member = path.split(".", 1)
        named = member
        for _, inner, outer in reversed(self.selected):
            named = named.replace(inner, outer, 1)
        return struct, member, named

    def view(self, path: str, comment: str, expr: str) -> list[str]:
        """Return a C++ function that gives the view `expr` of the member at `path`.

        `expr` writes the member as `{v}`, and `comment` writes its name as `{m}`. The function is
        named after the member's Python path below the struct. Inside an optional or a union it
        returns a `std::optional` of the view, empty when the presence byte or a tag does not
        select the member.

        Raises
        ------
        ValueError
            If another member's view of the struct has the function's name.
        """
        struct, member, named = self.named(path)
        function = named.replace(".", "_")
        self.claim(f"the C++ function {function} of struct {struct}", self.where)
        self.declared.add(function)
        value = expr.format(v=f"value.{member}")
        head = f"inline auto {function}(const struct {struct} &value) {{"
        if not self.selected:
            return [f"// {comment.format(m=named)}", head, f"    return {value};", "}"]
        selects = " && ".join(condition for condition, _, _ in self.selected)
        return [
            f"// {comment.format(m=named)} Empty when the member is not selected.",
            head,
            f"    using view = decltype({value});",
            f"    if (!({selects}))",
            "        return std::optional<view>();",
            f"    return std::optional<view>({value});",
            "}",
        ]

    def claim(self, what: str, owner: str, line: str = "") -> None:
        """Give the C name `what` to the Python name `owner`.

        A name given again with the same non-empty `line` is the same definition, such as a
        constant several fields need, and is accepted.

        Raises
        ------
        ValueError
            If `what` stands for another Python name already.
        """
        first, known = self.claimed.setdefault(what, (owner, line))
        if (known != line) if line else (first != owner):
            raise ValueError(f"{first} and {owner} both become {what}; rename one")

    def add_constants(self, lines: Sequence[str], owner: str) -> None:
        """Add the `#define` lines of the Python name `owner`, each once.

        Raises
        ------
        ValueError
            If a line defines a macro another Python name defined differently.
        """
        for line in lines:
            self.claim(f"the macro {line.split()[1]}", owner, line)
            if line not in self.constants:
                self.constants.append(line)

    def clean(self, name: str, index: int) -> str:
        """Return `name` as a C identifier: `_<index>` if it is not an ASCII identifier, with `_` after a keyword."""
        if not (name.isascii() and name.isidentifier()):
            return f"_{index}"
        return f"{name}_" if name in KEYWORDS else name

    def member(self, name: str, index: int) -> str:
        """Return `name` as a member or enumerator: `clean`, with `_` after a name a platform header defines as a macro."""
        name = self.clean(name, index)
        return f"{name}_" if name in MACROS else name

    def union_member(self, label: str, index: int) -> str:
        """Return the C name of the union member holding the type named `label`: its snake case, cleaned by `clean`."""
        return self.clean(snake(label), index)

    def pad(self, size: int) -> str:
        self.pads += 1
        return f"uint8_t _pad{self.pads - 1}[{size}];"

    def emitter(self, t: TypeDesc) -> KindEmitter:
        """Return the emitter of `t`'s kind.

        Raises
        ------
        ValueError
            If no emitter covers the kind.
        """
        try:
            return EMITTERS[t.kind]
        except KeyError:
            raise ValueError(
                f"{self.where}: {t.kind} is not supported in a generated header"
            ) from None

    def name(self, hint: str) -> str:
        """Return a struct name taken from `hint` that no other struct has."""
        base = self.clean(snake(hint), 0)
        name, n = base, 1
        while name in self.taken:
            n += 1
            name = f"{base}_{n}"
        self.taken.add(name)
        return name

    def struct(self, t: TypeDesc, name: str) -> str:
        """Define the struct of the record or tuple `t` unless an equal one exists, and return its C name."""
        cname = next((c for known, c in self.known if known == t), None)
        if cname is None:
            cname = self.name(name)
            self.known.append((t, cname))
        if cname not in self.defined:
            self.define(cname, t.members, t.size, t.label if t.kind == "record" else "")
        return cname

    def define(
        self,
        cname: str,
        members: Sequence[MemberDesc],
        size: int,
        comment: str,
        unit: str = "",
    ) -> None:
        """Write `struct cname` with `members` at their offsets and padding up to `size`, and its asserts.

        Raises
        ------
        ValueError
            If two members, or a member and a padding member, take one C name.
        """
        self.defined.add(cname)
        outer, self.scope = self.scope, cname
        parent = unit or comment or cname
        lines = [f"/* {text(comment)} */"] if comment else []
        lines.append(f"struct {cname} {{")
        at = 0
        for i, m in sorted(enumerate(members), key=lambda pair: pair[1].offset):
            if unit:
                self.where = f"{unit}.{m.name}"
            # Where the compiler places the member at its offset anyway, a padding member would take a
            # brace initialiser meant for the member.
            if m.offset > round_up(at, c_alignment(m.type)):
                pad = self.pad(m.offset - at)
                self.claim(f"the member {member_of(pad)} of struct {cname}", "padding")
                lines.append(f"    {pad} /* offset {at} */")
            name = self.member(m.name, i)
            declared = self.emitter(m.type).declare(m.type, name, self)
            first, _, kind_note = declared[0].partition(" /* ")
            for line in declared:
                self.claim(
                    f"the member {member_of(line)} of struct {cname}",
                    f"{parent}.{m.name}",
                )
            note = f"offset {m.offset}" + ("" if name == m.name else f", {m.name}")
            if kind_note:
                note += f"; {kind_note.removesuffix(' */')}"
            if m.doc:
                note += f"; {text(m.doc)}"
            lines.append(f"    {first} /* {note} */")
            lines.extend(f"    {line}" for line in declared[1:])
            self.asserts.append(
                f"SHAREDBOX_LAYOUT_ASSERT(offsetof(struct {cname}, {member_of(declared[0])}) == {m.offset});"
            )
            at = m.offset + (
                4 + m.type.capacity if m.type.kind in PREFIXED else m.type.size
            )
        if size > at:
            lines.append(
                f"    {self.pad(size - at)} /* offset {at} to the size, {size} */"
            )
        lines.append("};")
        self.structs.append("\n".join(lines))
        self.asserts.append(
            f"SHAREDBOX_LAYOUT_ASSERT(sizeof(struct {cname}) == {size});"
        )
        self.assert_alignment(cname, members)
        self.scope = outer

    def assert_alignment(
        self, cname: str, members: Sequence[MemberDesc], least: int = 1
    ) -> None:
        """Assert that `struct cname` has the largest `c_alignment` of `members`, or `least` if that is larger."""
        alignment = max([least, *(c_alignment(m.type) for m in members)])
        self.asserts.append(
            f"SHAREDBOX_LAYOUT_ASSERT(SHAREDBOX_ALIGNOF(struct {cname}) == {alignment});"
        )


def emit(units: Sequence[BoxDesc | ItemDesc], header: str, source: str) -> str:
    """Return the text of the header file `header` for `units`, which the modules `source` define.

    Raises
    ------
    ValueError
        If a field or member has a kind no emitter covers, two Python names become one C name,
        two of `units` become one struct, or the C++ namespace, which is the stem of `header`,
        would take the name of a struct, enum or function the header declares or of a global name it
        uses.
    """
    text, clashing = build(units, header, source, ())
    if clashing:
        text, _ = build(units, header, source, clashing)
    return text


def build(
    units: Sequence[BoxDesc | ItemDesc],
    header: str,
    source: str,
    reserved: Iterable[str],
) -> tuple[str, set[str]]:
    """Return the text of the header of `emit` with the names `reserved` kept from structs and types.

    The second value holds the wrappers' names that a struct or type took, which the next call
    gives as `reserved`: a wrapper's name is known only once its member is written, after the
    structs that came first have their names.
    """
    ctx = Context(reserved)
    wanted = [ctx.clean(snake(unit.name), 0) for unit in units]
    for i, (unit, cname) in enumerate(zip(units, wanted, strict=True)):
        if cname in wanted[:i]:
            raise ValueError(
                f"{header}: {units[wanted.index(cname)].name} and {unit.name} both become"
                f" struct {cname}; rename one"
            )
    blocked = set(ctx.taken)
    ctx.taken.update(wanted)
    names = [ctx.name(cname) if cname in blocked else cname for cname in wanted]
    for unit, cname in zip(units, names, strict=True):
        if isinstance(unit, ItemDesc) and unit.type.kind in ("record", "tuple"):
            ctx.known.append((unit.type, cname))
    validates: list[str] = []
    cpp: list[str] = [TEMPLATES]
    for unit, cname in zip(units, names, strict=True):
        comment = unit.qualname + (f": {unit.doc}" if unit.doc else "")
        prefix = cname.upper()
        ctx.add_constants(
            [f"#define {prefix}_SCHEMA_HASH UINT64_C(0x{unit.schema_hash:016x})"],
            unit.name,
        )
        if isinstance(unit, BoxDesc):
            members: Sequence[MemberDesc] = unit.fields
            ctx.define(cname, members, unit.record_size, comment, unit.name)
            ctx.add_constants(
                [f"#define {prefix}_RECORD_SIZE {unit.record_size}"], unit.name
            )
            for i, m in enumerate(members):
                ctx.add_constants(
                    [f"#define {prefix}_FIELD_{ctx.clean(m.name, i).upper()} {i}"],
                    f"{unit.name}.{m.name}",
                )
        elif unit.type.kind in ("record", "tuple"):
            members = unit.type.members
            if cname not in ctx.defined:
                ctx.define(cname, members, unit.type.size, comment, unit.name)
        else:
            if unit.type.kind in TEXT_KINDS:
                raise ValueError(
                    f"{unit.name}: a str or bytes stream item has no C struct of its size;"
                    " hold it in a record"
                )
            members = (MemberDesc("value", 0, unit.type),)
            ctx.define(cname, members, unit.type.size, comment, unit.name)
        ctx.owner = (
            "const sharedbox::handle &box"
            if isinstance(unit, BoxDesc)
            else "const sharedbox::stream &stream"
        )
        if isinstance(unit, BoxDesc):
            for function in ("record_values", "lengths_fit"):
                ctx.claim(
                    f"the C++ function {function} of struct {cname}",
                    f"{unit.name}'s generated {function}",
                )
            cpp.extend(box_functions(unit, cname, prefix, ctx))
        else:
            cpp.extend(item_check(unit, cname, prefix))
        checks = []
        for i, m in enumerate(members):
            ctx.where = f"{unit.name}.{m.name}"
            kind = ctx.emitter(m.type)
            name = ctx.member(m.name, i)
            ctx.add_constants(
                kind.constants(m.type, f"{prefix}_{ctx.clean(m.name, i).upper()}", ctx),
                ctx.where,
            )
            ctx.route = route_of(unit, prefix, i, ctx.clean(m.name, i))
            cpp.extend(kind.cpp(m.type, f"{cname}.{name}", ctx))
            if conditions := kind.invalid(m.type, f"v->{name}", ctx):
                checks.append(
                    f"    if ({' || '.join(conditions)}) return {i + 1}; /* {m.name} */"
                )
        validates.append(
            "\n".join(
                [
                    f"static inline int {cname}_validate(const struct {cname} *v) {{",
                    *(checks or ["    (void)v;"]),
                    "    return 0;",
                    "}",
                ]
            )
        )
    cpp.append(UPDATE)
    namespace = identifier(PurePath(header).stem)
    if (
        namespace
        in ctx.taken | ctx.declared | {f"{c}_validate" for c in names} | GLOBALS
    ):
        raise ValueError(
            f"{header}: the C++ namespace {namespace} would have the name of a struct,"
            " enum or function the header declares, or of a global name it uses;"
            " give the header another name"
        )
    guard = f"SHAREDBOX_GENERATED_{namespace.upper()}_H"
    text = "\n\n".join(
        [
            (
                f"/* Generated by sharedbox.codegen from {source}. Do not edit. */\n"
                f"#ifndef {guard}\n#define {guard}\n\n#include <stddef.h>\n#include <stdint.h>\n#include <sharedbox/codegen.h>"
            ),
            ASSERT,
            "\n".join(ctx.constants),
            f"#ifdef __cplusplus\nnamespace {namespace} {{\n#endif",
            "\n\n".join(ctx.structs),
            "\n".join(ctx.asserts),
            *validates,
            f"#ifdef __cplusplus\n}} // namespace {namespace}\n#endif",
            "#ifdef __cplusplus\n#include <optional>\n#include <sharedbox/sharedbox.hpp>\n"
            f"namespace {namespace} {{\n"
            + "".join(f"{line}\n" for line in cpp)
            + f"}} // namespace {namespace}\n#endif",
            f"#endif /* {guard} */\n",
        ]
    )
    return text, ctx.functions & ctx.taken


def route_of(unit: BoxDesc | ItemDesc, prefix: str, index: int, name: str) -> str:
    """Return the C++ expression of the `type_view` of member number `index` of the box or item `unit`.

    A box field is found by its index constant, made of `prefix`, the struct's, and `name`, the
    field's cleaned name. A stream item that is a record or tuple holds the member; any other
    item is the member itself.
    """
    if isinstance(unit, BoxDesc):
        return f"box.field_type({prefix}_FIELD_{name.upper()})"
    if unit.type.kind in ("record", "tuple"):
        return f"stream.item_type().member({index})"
    return "stream.item_type()"


def c_alignment(t: TypeDesc) -> int:
    """Return the alignment a C compiler gives the declaration of `t`.

    It differs from `t.alignment` only for an array, which is stored at a multiple of 64 but
    declared as a C array of its elements, and for a type holding one.
    """
    if t.kind == "array":
        dtype = str(t.extra["dtype"])
        size = DLPACK[dtype][1] // 8
        # A complex element is a struct of its real and imaginary parts.
        return size // 2 if dtype.startswith("complex") else size
    if t.members:
        header = (
            4 if t.kind in ("list", "set", "dict") else 8 if t.kind == "timed" else 1
        )
        return max(header, *(c_alignment(m.type) for m in t.members))
    return t.alignment


def mismatches(t: TypeDesc, view: str) -> list[str]:
    """Return C++ conditions, each true when the `sharedbox::type_view` at `view` differs from `t`."""
    found = [
        f"{view}.kind() != {t.code}",
        f"{view}.size() != {t.size}",
        f"{view}.alignment() != {t.alignment}",
    ]
    if t.capacity:
        found.append(f"{view}.capacity() != {t.capacity}")
    found.extend(
        f"{view}.{key}() != {t.extra[key]}"
        for key in ("slots", "stride")
        if key in t.extra
    )
    if "dtype" in t.extra:
        code, bits = DLPACK[str(t.extra["dtype"])]
        found.append(f"{view}.dtype().code != {code}")
        found.append(f"{view}.dtype().bits != {bits}")
    if "dims" in t.extra:
        dims = scalars.dims_of(t)
        found.append(f"{view}.shape().size() != {len(dims)}")
        found.extend(f"{view}.shape()[{i}] != {d}" for i, d in enumerate(dims))
    if t.members:
        found.append(f"{view}.count() != {len(t.members)}")
        for i, m in enumerate(t.members):
            found.append(f"{view}.member_offset({i}) != {m.offset}")
            found.extend(mismatches(m.type, f"{view}.member({i})"))
    return found


def returns_none_of(conditions: Sequence[str]) -> str:
    """Return a C++ return statement that is true when none of `conditions` holds."""
    return "    return !(" + " ||\n             ".join(conditions) + ");"


def box_functions(unit: BoxDesc, cname: str, prefix: str, ctx: Context) -> list[str]:
    """Return the C++ `check`, `read`, `lengths_fit`, `record_values` and `write` of the box `unit`, whose struct is `cname`.

    `record_values` passes a field of a kind in `WRITTEN` as the bytes in use, a `str` or `bytes`
    without the length before them and cut at the capacity. `lengths_fit` is false when a `str` or
    `bytes` has a length above its capacity, which `write` and `update` refuse.
    """
    struct = f"struct {cname}"
    conditions = [
        f"box.schema_hash() != {prefix}_SCHEMA_HASH",
        f"box.record_size() != {unit.record_size}",
        f"box.field_count() != {len(unit.fields)}",
    ]
    for i, m in enumerate(unit.fields):
        conditions.append(f"box.field({i}).offset != {m.offset}")
        conditions.extend(mismatches(m.type, f"box.field_type({i})"))
    values = []
    lengths = []
    for i, m in enumerate(unit.fields):
        member = f"value.{ctx.member(m.name, i)}"
        if m.type.kind in TEXT_KINDS:
            lengths.append(f"{member}_len > {m.type.capacity}")
        written = WRITTEN.get(m.type.kind)
        span = (
            written(m.type, m.offset, member)
            if written
            else f"bytes.subspan({m.offset}, {m.type.size})"
        )
        values.append(f"        {{{i}, {span}}},")
    fit = (
        [f"    return !({' || '.join(lengths)});"]
        if lengths
        else ["    (void)value;", "    return true;"]
    )
    return [
        f"template <> inline bool check<{struct}>(const sharedbox::handle &box) {{",
        returns_none_of(conditions),
        "}",
        f"template <> inline sharedbox::result<{struct}> read<{struct}>(const sharedbox::handle &box) {{",
        f"    {struct} value{{}};",
        "    if (box.record_size() != sizeof value)",
        "        return sharedbox::unexpected(sharedbox::status::range);",
        "    const sharedbox::result<std::uint64_t> done =",
        "        box.read_record(std::as_writable_bytes(std::span{&value, std::size_t{1}}));",
        "    if (!done)",
        "        return sharedbox::unexpected(done.error());",
        "    return value;",
        "}",
        f"inline bool lengths_fit(const {struct} &value) {{",
        *fit,
        "}",
        f"inline std::array<sharedbox::value, {len(unit.fields)}> record_values(const {struct} &value) {{",
        "    const std::span<const std::byte> bytes = std::as_bytes(std::span{&value, std::size_t{1}});",
        "    return {{",
        *values,
        "    }};",
        "}",
        f"inline sharedbox::result<void> write(sharedbox::handle &box, const {struct} &value,",
        "                                     sharedbox::seconds lock_timeout = sharedbox::seconds(5.0)) {",
        "    if (!lengths_fit(value))",
        "        return sharedbox::unexpected(sharedbox::status::range);",
        "    return box.write(record_values(value), lock_timeout);",
        "}",
    ]


def item_check(unit: ItemDesc, cname: str, prefix: str) -> list[str]:
    """Return the C++ `check` of the stream item type `unit`, whose struct is `cname`."""
    conditions = [
        f"stream.schema_hash() != {prefix}_SCHEMA_HASH",
        f"stream.item_size() != {unit.type.size}",
        *mismatches(unit.type, "item"),
    ]
    return [
        f"template <> inline bool check<struct {cname}>(const sharedbox::stream &stream) {{",
        "    const sharedbox::type_view item = stream.item_type();",
        returns_none_of(conditions),
        "}",
    ]


def member_of(line: str) -> str:
    """Return the name a C member declaration such as `char x[4];` declares, before any comment."""
    found = re.search(r"(\w+)(?:\[\d+\])*;\s*(?:/\*.*\*/\s*)?$", line)
    assert found is not None, line
    return found[1]


def snake(name: str) -> str:
    """Return `name` in lower case, with `_` where a capital follows a lower-case letter or digit."""
    return re.sub(r"(?<=[a-z0-9])(?=[A-Z])", "_", name).lower()


def identifier(text: str) -> str:
    """Return `text` as a C identifier, each character outside one replaced by `_`."""
    name = re.sub(r"\W", "_", text, flags=re.ASCII)
    if name[:1].isdigit():
        name = f"_{name}"
    return f"{name}_" if name in KEYWORDS else name


def text(doc: str) -> str:
    """Return `doc` on one line that cannot end a C comment."""
    return " ".join(doc.split()).replace("*/", "* /")
