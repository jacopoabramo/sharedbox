from __future__ import annotations

import os
import queue
import subprocess
from concurrent.futures import wait
from datetime import UTC, date, datetime, time, timedelta, timezone
from pathlib import Path
from typing import Any
from uuid import UUID

import numpy as np
import pytest
from codegen_types import (
    Access,
    Bag,
    Bin,
    Burst,
    Choices,
    Cleaned,
    Collections,
    Color,
    Dot,
    Either,
    Encoded,
    Grid,
    Labelled,
    Level,
    Nested,
    Pair,
    Perms,
    Pick,
    Point,
    Reading,
    Scalars,
    Shelf,
    Tagged,
    Tags,
)
from test_codegen_c import build, corpus

from sharedbox import BoundedSet, SharedBox, SharedStream, Timed
from sharedbox._native import Segment

EXPECTED: dict[type[SharedBox], dict[str, Any]] = {
    Scalars: {
        "flag": True,
        "count": -123456789012,
        "rate": 2.5,
        "phase": complex(1.5, -2.0),
        "i8": np.int8(-8),
        "i16": np.int16(-1600),
        "i32": np.int32(-320000),
        "u8": np.uint8(200),
        "u16": np.uint16(60000),
        "u32": np.uint32(4000000000),
        "u64": np.uint64(2**63 + 5),
        "f16": np.float16(1.5),
        "f32": np.float32(0.25),
        "c64": np.complex64(complex(0.5, -0.25)),
        "stamp": np.datetime64(1234567890123, "ns"),
    },
    Grid: {
        "image": np.arange(1, 7, dtype=np.float32).reshape(2, 3),
        "count": np.uint8(7),
        "mask": np.array([True, False, True]),
    },
    Nested: {
        "point": Point(1.25, np.int16(-3)),
        "tagged": (np.int8(-4), Point(2.5, np.int16(9))),
    },
    Encoded: {
        "label": "abc",
        "small": np.int8(-8),
        "medium": np.int16(-1600),
        "blob": b"\x00\xff",
        "day": date(2024, 2, 29),
        "clock": time(13, 45, 30, 250000, fold=1),
        "moment": datetime(2026, 12, 1, 8, 30, tzinfo=timezone(timedelta(hours=-5))),
        "span": timedelta(days=-1, seconds=5, microseconds=7),
        "ident": UUID("12345678-1234-5678-1234-567812345678"),
        "tagged": Labelled("xyz", np.int8(-2), np.int16(300)),
    },
    Choices: {
        "color": Color.BLUE,
        "access": Access.READ | Access.WRITE,
        "mode": b"x",
        "maybe": Point(1.5, np.int16(-2)),
        "samples": None,
        "shape": Point(2.5, np.int16(3)),
        "other": Color.GREEN,
        "pick": Pick(Color.RED, np.int8(-5)),
        "after": np.int8(9),
        "word": "hey",
        "byte": np.int8(-7),
        "perms": Perms(0b1011),
        "note": "ok",
        "level": Level.HIGH,
    },
    Collections: {
        "points": [Point(1.5, np.int16(-2)), Point(-0.25, np.int16(7))],
        "flags": [True, False, True],
        "ids": frozenset({np.int8(3), np.int8(-5)}),
        "marks": {np.int16(-300): True, np.int16(12): False},
        "names": [
            Labelled("ab", np.int8(1), np.int16(-2)),
            Labelled("cdefg", np.int8(3), np.int16(4)),
        ],
        "lookup": {"hi": np.int8(5), "abcde": np.int8(-6)},
        "spare": [np.int16(4), np.int16(-5)],
        "either": np.int8(3),
        "words": ["ab", "cdefg"],
        "reading": Timed(2.5, 123),
        "pair": (np.int8(-4), Timed(True, 456)),
    },
}
"""The values roundtrip.cpp compares with and writes, each different from the one in INITIAL."""

INITIAL: dict[type[SharedBox], dict[str, Any]] = {
    Scalars: {
        "flag": False,
        "count": 1,
        "rate": 0.5,
        "phase": complex(0, 1),
        "i8": np.int8(1),
        "i16": np.int16(1),
        "i32": np.int32(1),
        "u8": np.uint8(1),
        "u16": np.uint16(1),
        "u32": np.uint32(1),
        "u64": np.uint64(1),
        "f16": np.float16(0.5),
        "f32": np.float32(0.5),
        "c64": np.complex64(1),
        "stamp": np.datetime64(1, "ns"),
    },
    Grid: {
        "image": np.zeros((2, 3), dtype=np.float32),
        "count": np.uint8(1),
        "mask": np.zeros(3, dtype=bool),
    },
    Nested: {
        "point": Point(0.5, np.int16(1)),
        "tagged": (np.int8(1), Point(0.5, np.int16(1))),
    },
    Encoded: {
        "label": "z",
        "small": np.int8(1),
        "medium": np.int16(1),
        "blob": b"",
        "day": date(2000, 1, 1),
        "clock": time(1, tzinfo=UTC),
        "moment": datetime(2000, 1, 1, tzinfo=UTC),
        "span": timedelta(1),
        "ident": UUID(int=1),
        "tagged": Labelled("", np.int8(1), np.int16(1)),
    },
    Choices: {
        "color": Color.RED,
        "access": Access(0),
        "mode": "fast",
        "maybe": None,
        "samples": np.array([1, 2, 3], dtype=np.int8),
        "shape": np.int8(1),
        "other": Point(0.5, np.int16(1)),
        "pick": Pick(None, np.int8(1)),
        "after": np.int8(1),
        "word": np.int8(1),
        "byte": "z",
        "perms": Perms(0),
        "note": None,
        "level": Level.LOW,
    },
    Collections: {
        "points": [],
        "flags": [False],
        "ids": frozenset(),
        "marks": {},
        "names": [],
        "lookup": {"z": np.int8(1)},
        "spare": None,
        "either": [np.int16(1)],
        "words": [],
        "reading": Timed(0.5, 1),
        "pair": (np.int8(1), Timed(False, 1)),
    },
}

BOXES = [pytest.param(cls, id=cls.__name__) for cls in EXPECTED]


@pytest.fixture(scope="module")
def program(tmp_path_factory: pytest.TempPathFactory) -> Path:
    folder = tmp_path_factory.mktemp("roundtrip")
    built = build(corpus(), folder, "roundtrip")
    assert built.returncode == 0, built.stdout + built.stderr
    return next(folder.rglob("roundtrip.exe" if os.name == "nt" else "roundtrip"))


def run(
    program: Path, mode: str, type_name: str, name: str, *what: str
) -> subprocess.CompletedProcess[str]:
    return subprocess.run(
        [program, mode, type_name, name, *what],
        capture_output=True,
        text=True,
        check=False,
    )


def plain(values: dict[str, Any]) -> dict[str, Any]:
    return {
        key: value.tolist() if isinstance(value, np.ndarray) else value
        for key, value in values.items()
    }


@pytest.mark.parametrize("cls", BOXES)
def test_cpp_reads_what_python_wrote(
    program: Path, unique_name: str, cls: type[SharedBox]
) -> None:
    """Read each corpus box Python made into its generated struct and find every value."""
    with cls.create(unique_name, **EXPECTED[cls]):
        result = run(program, "expect", cls.__name__.lower(), unique_name)
    assert result.returncode == 0, result.stdout


@pytest.mark.parametrize("level", list(Level))
def test_an_int_enum_cast_matches_python(
    program: Path, unique_name: str, level: Level
) -> None:
    """Cast an IntEnum member read in C++ to an integer and find the int() Python gives."""
    with Choices.create(unique_name, **{**INITIAL[Choices], "level": level}) as box:
        result = run(program, "level", "choices", unique_name)
        assert (result.returncode, result.stdout.split()) == (
            0,
            [str(int(box.level))],
        )


def test_an_optional_str_value_carries_its_length(
    program: Path, unique_name: str
) -> None:
    """Read the length and the bytes of an optional str through value() in C++."""
    with Choices.create(unique_name, **EXPECTED[Choices]):
        result = run(program, "note", "choices", unique_name)
    assert (result.returncode, result.stdout.split()) == (0, ["2", "ok"])


@pytest.mark.parametrize("cls", BOXES)
def test_python_reads_what_cpp_wrote(
    program: Path, unique_name: str, cls: type[SharedBox]
) -> None:
    """Write each corpus box from its generated struct and read the values in Python."""
    with cls.create(unique_name, **INITIAL[cls]) as box:
        result = run(program, "fill", cls.__name__.lower(), unique_name)
        assert result.returncode == 0, result.stdout
        assert plain(box.snapshot()) == plain(EXPECTED[cls])


def test_python_refuses_a_bool_cpp_wrote_as_2(program: Path, unique_name: str) -> None:
    """Name the bool in validate and refuse to read it in Python after C++ wrote 2 to it."""
    with Scalars.create(unique_name, **INITIAL[Scalars]) as box:
        result = run(program, "corrupt", "scalars", unique_name)
        assert (result.returncode, result.stdout.strip()) == (0, "1")
        with pytest.raises(ValueError, match=r"Scalars\.flag: the stored value"):
            box.flag  # noqa: B018


@pytest.mark.parametrize(
    ("field", "index"),
    [
        ("color", 1),
        ("access", 2),
        ("mode", 3),
        ("maybe", 4),
        ("samples", 5),
        ("shape", 6),
        ("other", 7),
        ("pick", 8),
        ("word", 10),
        ("level", 14),
    ],
)
def test_python_refuses_a_choice_cpp_broke(
    program: Path, unique_name: str, field: str, index: int
) -> None:
    """Name each choice field C++ broke in validate and refuse to read it in Python."""
    with Choices.create(unique_name, **INITIAL[Choices]) as box:
        result = run(program, "corrupt", "choices", unique_name, field)
        assert (result.returncode, result.stdout.strip()) == (0, str(index))
        with pytest.raises(ValueError, match=rf"Choices\.{field}"):
            getattr(box, field)


def test_python_refuses_a_list_element_cpp_wrote_as_2(
    program: Path, unique_name: str
) -> None:
    """Name the list in validate and refuse to read its elements in Python after C++ wrote 2 to a bool in it."""
    with Collections.create(unique_name, **INITIAL[Collections]) as box:
        result = run(program, "corrupt", "collections", unique_name)
        assert (result.returncode, result.stdout.strip()) == (0, "2")
        with pytest.raises(ValueError, match=r"Collections\.flags"):
            list(box.flags)


def test_a_write_replaces_the_timed_mark_with_the_time_of_the_write(
    program: Path, unique_name: str
) -> None:
    """Store a timestamp that follows the epoch, not SBX_TIMED_MARK, after C++ wrote the mark to a Timed field."""
    with Collections.create(unique_name, **INITIAL[Collections]) as box:
        result = run(program, "mark", "collections", unique_name)
        assert result.returncode == 0, result.stdout
        assert box.reading.value == 0.5
        assert box.reading.timestamp_ns > 1


def test_check_refuses_another_layout(program: Path, unique_name: str) -> None:
    """Refuse a box with Scalars' schema hash whose count and rate fields swapped offsets."""
    layout = Scalars.__layout__
    natives = [spec.native for spec in layout.fields]
    count, rate = layout.by_name["count"].index, layout.by_name["rate"].index
    natives[count], natives[rate] = (
        natives[count]._replace(offset=natives[rate].offset),
        natives[rate]._replace(offset=natives[count].offset),
    )
    segment = Segment.create(
        unique_name,
        natives,
        [spec.label for spec in layout.fields],
        layout.record_size,
        layout.schema_hash,
        1.0,
        [],
    )
    try:
        result = run(program, "expect", "scalars", unique_name)
    finally:
        segment.close()
    assert (result.returncode, result.stdout.strip()) == (3, "check refused")


@pytest.mark.parametrize(
    ("item", "type_name"),
    [
        (Point, "point"),
        (Pair, "pair"),
        (Cleaned, "cleaned"),
        (Labelled, "labelled"),
        (Tagged, "tagged"),
        (Pick, "pick"),
        (Either, "either"),
        (Burst, "burst"),
        (Reading, "reading"),
    ],
)
def test_check_accepts_a_stream_of_the_item(
    program: Path, unique_name: str, item: object, type_name: str
) -> None:
    """Accept a stream Python made of each corpus item type."""
    with SharedStream.create(item, unique_name, capacity=2):
        result = run(program, "stream", type_name, unique_name)
    assert (result.returncode, result.stdout.strip()) == (0, "check passed")


def test_update_changes_one_field_and_counts_only_it(
    program: Path, unique_name: str
) -> None:
    """Add 1 to count with update and count a write on count alone."""
    seen: queue.Queue[str] = queue.Queue()
    with Scalars.create(unique_name, **INITIAL[Scalars]) as box:
        watches = {name: box.watch(name) for name in INITIAL[Scalars]}
        futures = {name: watch.future() for name, watch in watches.items()}
        box.events.connect(lambda info: seen.put(info.signal.name))
        result = run(program, "update", "scalars", unique_name)
        assert (result.returncode, result.stdout.strip()) == (0, "2")
        assert seen.get(timeout=5) == "count"
        futures.pop("count").result(timeout=5)
        done, _ = wait(futures.values(), timeout=0.3)
        assert not done
        assert seen.empty()
        assert plain(box.snapshot()) == plain({**INITIAL[Scalars], "count": 2})


def test_update_that_throws_leaves_the_record_and_releases_the_lock(
    program: Path, unique_name: str
) -> None:
    """Leave the record unchanged and the lock free when the change of an update throws."""
    with Scalars.create(unique_name, **INITIAL[Scalars]) as box:
        result = run(program, "update-throws", "scalars", unique_name)
        assert result.returncode == 0, result.stdout
        assert plain(box.snapshot()) == plain(EXPECTED[Scalars])


@pytest.mark.parametrize(
    ("rule", "field"),
    [
        ("record_len", "tagged"),
        ("date_low", "day"),
        ("date_high", "day"),
        ("time_negative", "clock"),
        ("time_day", "clock"),
        ("time_flags", "clock"),
        ("time_naive_offset", "clock"),
        ("time_offset", "clock"),
        ("datetime_flags", "moment"),
        ("datetime_range", "moment"),
        ("datetime_micros_low", "moment"),
        ("datetime_wall_high", "moment"),
        ("datetime_wall_low", "moment"),
        ("timedelta_days", "span"),
        ("timedelta_seconds", "span"),
        ("timedelta_micros", "span"),
    ],
)
def test_validate_and_python_refuse_what_cpp_broke(
    program: Path, unique_name: str, rule: str, field: str
) -> None:
    """Name the broken field in validate and refuse to read it in Python, for each rule."""
    index = Encoded.__layout__.by_name[field].index + 1
    with Encoded.create(unique_name, **EXPECTED[Encoded]) as box:
        result = run(program, "corrupt", "encoded", unique_name, rule)
        assert (result.returncode, result.stdout.strip()) == (0, str(index))
        with pytest.raises(ValueError, match=rf"Encoded\.{field}\b"):
            getattr(box, field)


def test_write_refuses_a_str_longer_than_its_capacity(
    program: Path, unique_name: str
) -> None:
    """Refuse in C++ write a str field whose length is above its capacity, leaving the box as it was."""
    with Encoded.create(unique_name, **INITIAL[Encoded]) as box:
        result = run(program, "corrupt", "encoded", unique_name, "label_len")
        assert (result.returncode, result.stdout.strip()) == (2, "1")
        assert plain(box.snapshot()) == plain(INITIAL[Encoded])


def test_validate_accepts_a_str_of_its_capacity_and_refuses_one_byte_more(
    program: Path, unique_name: str
) -> None:
    """Accept a str of Capacity(5) with length 5 and refuse length 6, which falls in its padding."""
    with Encoded.create(unique_name, **INITIAL[Encoded]) as box:
        full = run(program, "corrupt", "encoded", unique_name, "label_len_full")
        assert (full.returncode, full.stdout.strip()) == (0, "0")
        assert box.label == "abcde"
        longer = run(program, "corrupt", "encoded", unique_name, "label_len")
        assert (longer.returncode, longer.stdout.strip()) == (2, "1")
        assert box.label == "abcde"


def test_validate_names_a_str_with_invalid_utf8(
    program: Path, unique_name: str
) -> None:
    """Name the str field in validate after C++ wrote bytes that are not UTF-8 to it."""
    index = Encoded.__layout__.by_name["label"].index + 1
    with Encoded.create(unique_name, **EXPECTED[Encoded]):
        result = run(program, "corrupt", "encoded", unique_name, "label_utf8")
    assert (result.returncode, result.stdout.strip()) == (0, str(index))


def test_update_refuses_a_text_length_above_capacity(
    program: Path, unique_name: str
) -> None:
    """Return status::range from an update that sets a str or bytes length above its capacity, then write."""
    with Encoded.create(unique_name, **INITIAL[Encoded]) as box:
        result = run(program, "update-length", "encoded", unique_name)
        assert result.returncode == 0, result.stdout
        assert plain(box.snapshot()) == plain(EXPECTED[Encoded])


def test_python_finds_what_cpp_added(program: Path, unique_name: str) -> None:
    """Read the set and dict C++ changed through the generated helpers, in Python, and find each element."""
    with Tags.create(unique_name, ids=frozenset(), marks={}, points=frozenset()) as box:
        result = run(program, "add-tags", "tags", unique_name)
        assert result.returncode == 0, result.stdout
        assert box.ids == frozenset({np.int8(3), np.int8(-5)})
        assert 3 in box.ids
        assert -5 in box.ids
        assert 9 not in box.ids
        assert [(int(key), value) for key, value in box.marks.items()] == [
            (12, False),
            (-300, True),
        ]


def test_cpp_finds_what_python_added(program: Path, unique_name: str) -> None:
    """Find in C++ each element and key Python stored, and miss one it did not."""
    marks = {np.int16(12): False, np.int16(-300): True}
    with Tags.create(
        unique_name,
        ids=frozenset({np.int8(3), np.int8(-5)}),
        marks=marks,
        points=frozenset(),
    ):
        result = run(program, "find-tags", "tags", unique_name)
    assert result.returncode == 0, result.stdout


def test_a_record_set_with_dirty_padding_is_found(
    program: Path, unique_name: str
) -> None:
    """Find and add set elements C++ filled with 0xAA before its members, so equal ones are not stored twice."""
    first = Dot(np.int8(1), 2.5)
    with Tags.create(
        unique_name, ids=frozenset(), marks={}, points=frozenset({first})
    ) as box:
        result = run(program, "dirty-points", "tags", unique_name)
        assert result.returncode == 0, result.stdout
        assert box.points == frozenset({first, Dot(np.int8(2), 0.5)})
        assert Dot(np.int8(2), 0.5) in box.points


def test_cpp_adds_to_sets_in_a_record_and_an_optional(
    program: Path, unique_name: str
) -> None:
    """Add to the set of a record and of a present optional in C++, and refuse the set of an absent one."""
    empty = Bin(np.int8(0), BoundedSet(np.int8, capacity=3))
    with Shelf.create(unique_name, bin=empty, spare=None) as box:
        result = run(program, "nested-shelf", "shelf", unique_name)
        assert result.returncode == 0, result.stdout
        assert box.bin.ids == frozenset({np.int8(1)})
        assert box.spare == frozenset({np.int8(2)})


@pytest.mark.parametrize(("item", "type_name"), [(Bag, "bag"), (Bin, "bin")])
def test_cpp_changes_the_set_of_a_stream_item(
    program: Path, unique_name: str, item: object, type_name: str
) -> None:
    """Add to, find in and erase from the set of an item copy, a bare set or a record's, with the stream's type."""
    with SharedStream.create(item, unique_name, capacity=2):
        result = run(program, "stream-add", type_name, unique_name)
    assert result.returncode == 0, result.stdout


def test_cpp_puts_str_keys_in_a_dict(program: Path, unique_name: str) -> None:
    """Put and erase str keys of a dict in C++ with string_views, refuse one over its capacity, and read the dict in Python."""
    with Collections.create(unique_name, **INITIAL[Collections]) as box:
        result = run(program, "put-lookup", "collections", unique_name)
        assert result.returncode == 0, result.stdout
        assert dict(box.lookup) == {"ab": 8}
