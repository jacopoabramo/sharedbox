"""Box classes and stream item types the header generator's tests describe and emit."""

import enum
from dataclasses import dataclass, make_dataclass
from datetime import date, datetime, time, timedelta
from typing import Annotated, Any, Literal
from uuid import UUID

import numpy as np

from sharedbox import (
    BoundedDict,
    BoundedList,
    BoundedSet,
    Capacity,
    DType,
    Shape,
    SharedBox,
    Timed,
    field,
)


class Scalars(SharedBox):
    """One field of each fixed-size scalar kind."""

    flag: bool
    """Set when the run is armed."""
    count: int = field(doc="Samples taken so far.")
    rate: float
    phase: complex
    i8: np.int8
    i16: np.int16
    i32: np.int32
    u8: np.uint8
    u16: np.uint16
    u32: np.uint32
    u64: np.uint64
    f16: np.float16
    f32: np.float32
    c64: np.complex64
    stamp: np.datetime64


@dataclass(frozen=True)
class Point:
    x: float
    y: np.int16


Pair = tuple[np.int8, float]


class Grid(SharedBox):
    image: Annotated[np.ndarray, Shape((2, 3)), DType("float32")]
    count: np.uint8
    mask: Annotated[np.ndarray, Shape((3,)), DType("bool")]


class Nested(SharedBox):
    point: Point
    tagged: tuple[np.int8, Point]


Cleaned = make_dataclass("Cleaned", [("int", int), ("größe", float)], frozen=True)
Cleaned.__module__ = __name__


class Waves(SharedBox):
    """Complex arrays, whose C alignment is half their element size."""

    small: Annotated[np.ndarray, Shape((2,)), DType("complex64")]
    large: Annotated[np.ndarray, Shape((2,)), DType("complex128")]


@dataclass(frozen=True)
class Labelled:
    name: Annotated[str, Capacity(5)]
    a: np.int8
    b: np.int16


Tagged = tuple[Annotated[str, Capacity(5)], np.int8, np.int16]


class Encoded(SharedBox):
    """One field of each encoded scalar kind."""

    label: Annotated[str, Capacity(5)]
    small: np.int8
    medium: np.int16
    blob: Annotated[bytes, Capacity(3)]
    day: date
    clock: time
    moment: datetime
    span: timedelta
    ident: UUID
    tagged: Labelled


class Color(enum.Enum):
    RED = 10
    GREEN = 20
    BLUE = 30


class Level(enum.IntEnum):
    """An integer enum that numbers itself from 0, as the header needs."""

    @staticmethod
    def _generate_next_value_(
        name: str, start: int, count: int, last_values: list[Any]
    ) -> int:
        return count

    LOW = enum.auto()
    HIGH = enum.auto()


class Access(enum.Flag):
    READ = 1
    WRITE = 4


class Perms(enum.IntFlag):
    READ = 1
    WRITE = 2
    ADMIN = 12


@dataclass(frozen=True)
class Pick:
    color: Color | None
    tail: np.int8


Either = Point | np.int8


class Choices(SharedBox):
    """One field of each choice kind, and choices inside a record."""

    color: Color
    access: Access
    mode: Literal["fast", 3, None, True, b"x", Color.RED]  # noqa: PYI061
    maybe: Point | None
    samples: Annotated[np.ndarray, Shape((3,)), DType("int8")] | None
    shape: Point | Color | np.int8
    other: Point | Color | np.int8
    pick: Pick
    after: np.int8
    word: Annotated[str, Capacity(5)] | np.int8
    byte: Annotated[str, Capacity(5)] | np.int8
    perms: Perms
    note: Annotated[str, Capacity(5)] | None
    level: Level


class Cased(SharedBox):
    """A literal whose values need cleaning to be enumerators."""

    mode: Literal["default", "x y", "Fast", "fast"]


class Collections(SharedBox):
    """One field of each collection kind, and Timed values."""

    points: Annotated[BoundedList[Point], Capacity(3)]
    flags: Annotated[BoundedList[bool], Capacity(5)]
    ids: Annotated[BoundedSet[np.int8], Capacity(4)]
    marks: Annotated[BoundedDict[np.int16, bool], Capacity(2)]
    names: Annotated[BoundedList[Labelled], Capacity(2)]
    lookup: Annotated[BoundedDict[Annotated[str, Capacity(5)], np.int8], Capacity(2)]
    spare: Annotated[BoundedList[np.int16], Capacity(3)] | None
    either: Annotated[BoundedList[np.int16], Capacity(3)] | np.int8
    words: Annotated[BoundedList[Annotated[str, Capacity(5)]], Capacity(2)]
    reading: Timed[float]
    pair: tuple[np.int8, Timed[bool]]


@dataclass(frozen=True)
class Dot:
    """A set element with seven bytes of padding after its first member."""

    index: np.int8
    weight: float


class Tags(SharedBox):
    """Sets and a dict the generated helpers change."""

    ids: Annotated[BoundedSet[np.int8], Capacity(4)]
    marks: Annotated[BoundedDict[np.int16, bool], Capacity(2)]
    points: Annotated[BoundedSet[Dot], Capacity(2)]


Bag = Annotated[BoundedSet[np.int8], Capacity(3)]


@dataclass(frozen=True)
class Bin:
    """A stream item type whose record holds a set after another member."""

    count: np.int8
    ids: Annotated[BoundedSet[np.int8], Capacity(3)]


class Shelf(SharedBox):
    """A set inside a record and a set inside an optional."""

    bin: Bin
    spare: Annotated[BoundedSet[np.int8], Capacity(2)] | None


Burst = Annotated[BoundedList[np.int16], Capacity(4)]


@dataclass(frozen=True)
class Track:
    """A stream item type whose record holds a list."""

    samples: Annotated[BoundedList[np.int16], Capacity(3)]


Reading = tuple[int, Timed[float]]
