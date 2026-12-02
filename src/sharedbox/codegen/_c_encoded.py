"""C forms of the encoded scalar kinds: text, dates, times, durations and UUIDs."""

from __future__ import annotations

from dataclasses import dataclass
from typing import TYPE_CHECKING

if TYPE_CHECKING:
    from ._c import Context
    from ._describe import TypeDesc

CLOCK = "struct { int64_t micros; int16_t offset_minutes; uint8_t flags; uint8_t reserved[5]; }"
TIME_FLAGS = ("#define SBX_TIME_NAIVE 1", "#define SBX_TIME_FOLD 2")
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
    defines: tuple[str, ...] = ()
    """Preprocessor lines the kind needs, written as they are."""
    suffix: str = ""
    """What follows the member's name, such as an array's size."""

    def declare(self, t: TypeDesc, name: str, ctx: Context) -> list[str]:
        return [f"{self.ctype} {name}{self.suffix};"]

    def invalid(self, t: TypeDesc, expr: str, ctx: Context) -> list[str]:
        return [rule.format(v=expr) for rule in self.rules]

    def constants(self, t: TypeDesc, prefix: str, ctx: Context) -> list[str]:
        return list(self.defines)

    def cpp(self, t: TypeDesc, path: str, ctx: Context) -> list[str]:
        return []


class Text:
    """A `str`, `bytes` or `decimal`: its length, then its capacity in bytes."""

    def declare(self, t: TypeDesc, name: str, ctx: Context) -> list[str]:
        match t.kind:
            case "str":
                note = " /* UTF-8; validate does not check it */"
            case "decimal":
                note = " /* text Decimal parses; validate does not check it */"
            case _:
                note = ""
        return [f"uint32_t {name}_len;", f"char {name}[{t.capacity}];{note}"]

    def invalid(self, t: TypeDesc, expr: str, ctx: Context) -> list[str]:
        return [f"{expr}_len > {t.capacity}"]

    def constants(self, t: TypeDesc, prefix: str, ctx: Context) -> list[str]:
        return [f"#define {prefix}_CAPACITY {t.capacity}"]

    def cpp(self, t: TypeDesc, path: str, ctx: Context) -> list[str]:
        struct, member = path.split(".", 1)
        function = member.replace(".", "_")
        ctx.claim(f"the C++ function {function} of struct {struct}", ctx.where)
        return [
            f"// The bytes of {member} in use, at most its capacity.",
            f"inline std::string_view {function}(const struct {struct} &value) {{",
            f"    return {{value.{member}, value.{member}_len < {t.capacity} ? value.{member}_len : {t.capacity}}};",
            "}",
        ]


TEXT = Text()
DATE = Encoded("int32_t", ("{v} < 1", "{v} > 3652059"))
TIME = Encoded(
    CLOCK, ("{v}.micros < 0", f"{{v}}.micros >= {DAY}", *CLOCK_RULES), TIME_FLAGS
)
DATETIME = Encoded(
    CLOCK,
    (
        *CLOCK_RULES,
        f"{{v}}.micros < {MIN_WALL - DAY}",
        f"{{v}}.micros > {MAX_WALL + DAY}",
        f"{WALL} < {MIN_WALL}",
        f"{WALL} > {MAX_WALL}",
    ),
    TIME_FLAGS,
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
