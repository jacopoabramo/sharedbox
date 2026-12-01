"""C forms of the encoded kinds: text, dates, times, durations and UUIDs."""

from __future__ import annotations

from dataclasses import dataclass
from typing import TYPE_CHECKING

if TYPE_CHECKING:
    from ._c import Context
    from ._describe import TypeDesc

CLOCK = "struct { int64_t micros; int16_t offset_minutes; uint8_t flags; uint8_t reserved[5]; }"
MIN_WALL = -62135596800000000
"""Microseconds from 1970-01-01T00:00 to 0001-01-01T00:00."""
MAX_WALL = 253402300799999999
"""Microseconds from 1970-01-01T00:00 to 9999-12-31T23:59:59.999999."""
DAY = 86400000000
"""Microseconds in a day."""
WALL = (
    "{v}.micros + (({v}.flags & 1) != 0 ? 0 : {v}.offset_minutes * INT64_C(60000000))"
)
"""The wall time of a datetime, which its range rules check after its micros, so the sum cannot overflow."""
CLOCK_RULES = (
    "({v}.flags & ~3) != 0",
    "{v}.offset_minutes < -1439",
    "{v}.offset_minutes > 1439",
    "(({v}.flags & 1) != 0 && {v}.offset_minutes != 0)",
)


@dataclass(frozen=True)
class Encoded:
    """A kind stored as one fixed-size C type, with rules on its value."""

    ctype: str
    rules: tuple[str, ...] = ()
    """C conditions with `{v}` for the value, each true when the value breaks a rule."""
    suffix: str = ""
    """What follows the member's name, such as an array's size."""
    note: str = ""
    """What the member's comment says about its value."""

    def declare(self, t: TypeDesc, name: str, ctx: Context) -> list[str]:
        comment = f" /* {self.note} */" if self.note else ""
        return [f"{self.ctype} {name}{self.suffix};{comment}"]

    def invalid(self, t: TypeDesc, expr: str, ctx: Context) -> list[str]:
        return [rule.format(v=expr) for rule in self.rules]

    def constants(self, t: TypeDesc, prefix: str, ctx: Context) -> list[str]:
        return []

    def cpp(self, t: TypeDesc, path: str, ctx: Context) -> list[str]:
        return []


class Text:
    """A `str` or `bytes`: its length, then its capacity in bytes."""

    def declare(self, t: TypeDesc, name: str, ctx: Context) -> list[str]:
        note = f" /* UTF-8, at most {t.capacity} bytes */" if t.kind == "str" else ""
        return [f"uint32_t {name}_len;", f"char {name}[{t.capacity}];{note}"]

    def invalid(self, t: TypeDesc, expr: str, ctx: Context) -> list[str]:
        rules = [f"{expr}_len > {t.capacity}"]
        if t.kind == "str":
            rules.append(f"!sbx_utf8_valid({expr}, {expr}_len)")
        return rules

    def constants(self, t: TypeDesc, prefix: str, ctx: Context) -> list[str]:
        return [f"#define {prefix}_CAPACITY {t.capacity}"]

    def cpp(self, t: TypeDesc, path: str, ctx: Context) -> list[str]:
        cap = t.capacity
        return ctx.view(
            path,
            "The bytes of {m} in use, at most its capacity.",
            f"std::string_view({{v}}, {{v}}_len < {cap} ? {{v}}_len : {cap})",
        )


def written(t: TypeDesc, offset: int, expr: str) -> str:
    """Return the C++ span of the bytes in use of the text at `offset` of the record, without its length and cut at the capacity."""
    length = f"{expr}_len"
    return f"bytes.subspan({offset + 4}, {length} < {t.capacity} ? {length} : {t.capacity})"


TEXT = Text()
DATE = Encoded(
    "int32_t", ("{v} < 1", "{v} > 3652059"), note="ordinal of date.toordinal()"
)
TIME = Encoded(CLOCK, ("{v}.micros < 0", f"{{v}}.micros >= {DAY}", *CLOCK_RULES))
DATETIME = Encoded(
    CLOCK,
    (
        *CLOCK_RULES,
        f"{{v}}.micros < {MIN_WALL - DAY}",
        f"{{v}}.micros > {MAX_WALL + DAY}",
        f"{WALL} < {MIN_WALL}",
        f"{WALL} > {MAX_WALL}",
    ),
)
TIMEDELTA = Encoded(
    "struct { int32_t days; int32_t seconds; int32_t microseconds; }",
    (
        "{v}.days < -999999999",
        "{v}.days > 999999999",
        "{v}.seconds < 0",
        "{v}.seconds > 86399",
        "{v}.microseconds < 0",
        "{v}.microseconds > 999999",
    ),
)
UUID = Encoded("uint8_t", suffix="[16]")
