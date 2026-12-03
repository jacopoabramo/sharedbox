"""C forms of the fixed-size kinds: scalars, records, tuples and arrays."""

from __future__ import annotations

from dataclasses import dataclass
from typing import TYPE_CHECKING

if TYPE_CHECKING:
    from ._c import Context
    from ._describe import TypeDesc

COMPLEX = "struct { double real; double imag; }"
COMPLEX64 = "struct { float real; float imag; }"
ELEMENTS: dict[str, str] = {
    "bool": "sbx_bool",
    "int8": "int8_t",
    "int16": "int16_t",
    "int32": "int32_t",
    "int64": "int64_t",
    "uint8": "uint8_t",
    "uint16": "uint16_t",
    "uint32": "uint32_t",
    "uint64": "uint64_t",
    "float16": "sbx_float16",
    "bfloat16": "sbx_bfloat16",
    "float32": "float",
    "float64": "double",
    "complex64": COMPLEX64,
    "complex128": COMPLEX,
}


@dataclass(frozen=True)
class Scalar:
    """A kind stored as one C type."""

    ctype: str
    rule: str = ""
    """The C condition true when the value at `{expr}` breaks the kind's rule."""

    def declare(self, t: TypeDesc, name: str, ctx: Context) -> list[str]:
        return [f"{self.ctype} {name};"]

    def invalid(self, t: TypeDesc, expr: str, ctx: Context) -> list[str]:
        return [self.rule.format(expr=expr)] if self.rule else []

    def constants(self, t: TypeDesc, prefix: str, ctx: Context) -> list[str]:
        return []

    def cpp(self, t: TypeDesc, path: str, ctx: Context) -> list[str]:
        return []


class Array:
    """A fixed-shape array, a C array of its element type."""

    def declare(self, t: TypeDesc, name: str, ctx: Context) -> list[str]:
        dims = "".join(f"[{d}]" for d in dims_of(t))
        return [f"{ELEMENTS[str(t.extra['dtype'])]} {name}{dims};"]

    def invalid(self, t: TypeDesc, expr: str, ctx: Context) -> list[str]:
        if str(t.extra["dtype"]) == "bool":
            return [f"!sbx_bools_valid({expr}, sizeof {expr})"]
        return []

    def constants(self, t: TypeDesc, prefix: str, ctx: Context) -> list[str]:
        return [f"#define {prefix}_DIM{i} {d}" for i, d in enumerate(dims_of(t))]

    def cpp(self, t: TypeDesc, path: str, ctx: Context) -> list[str]:
        return []


class Compound:
    """A record or a tuple, a nested struct whose members follow their own kinds."""

    def declare(self, t: TypeDesc, name: str, ctx: Context) -> list[str]:
        hint = t.label if t.kind == "record" and t.label else f"{ctx.scope}_{name}"
        return [f"struct {ctx.struct(t, hint)} {name};"]

    def invalid(self, t: TypeDesc, expr: str, ctx: Context) -> list[str]:
        return [
            condition
            for i, m in enumerate(t.members)
            for condition in ctx.emitter(m.type).invalid(
                m.type, f"{expr}.{ctx.member(m.name, i)}", ctx
            )
        ]

    def constants(self, t: TypeDesc, prefix: str, ctx: Context) -> list[str]:
        return [
            line
            for i, m in enumerate(t.members)
            for line in ctx.emitter(m.type).constants(
                m.type, f"{prefix}_{ctx.clean(m.name, i).upper()}", ctx
            )
        ]

    def cpp(self, t: TypeDesc, path: str, ctx: Context) -> list[str]:
        found = []
        for i, m in enumerate(t.members):
            with ctx.inside(i):
                found.extend(
                    ctx.emitter(m.type).cpp(
                        m.type, f"{path}.{ctx.member(m.name, i)}", ctx
                    )
                )
        return found


def dims_of(t: TypeDesc) -> tuple[int, ...]:
    dims = t.extra["dims"]
    assert isinstance(dims, tuple)
    return dims


BOOL = Scalar("sbx_bool", "*(const uint8_t *)&{expr} > 1")
INT = Scalar("int64_t")
FLOAT = Scalar("double")
COMPLEX_SCALAR = Scalar(COMPLEX)
INT8 = Scalar("int8_t")
INT16 = Scalar("int16_t")
INT32 = Scalar("int32_t")
UINT8 = Scalar("uint8_t")
UINT16 = Scalar("uint16_t")
UINT32 = Scalar("uint32_t")
UINT64 = Scalar("uint64_t")
FLOAT16 = Scalar("sbx_float16")
FLOAT32 = Scalar("float")
COMPLEX64_SCALAR = Scalar(COMPLEX64)
DATETIME64 = Scalar("sbx_datetime64")
ARRAY = Array()
COMPOUND = Compound()
