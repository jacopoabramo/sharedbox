from __future__ import annotations

import os
import queue
import subprocess
from concurrent.futures import wait
from pathlib import Path
from typing import Any

import numpy as np
import pytest
from codegen_types import Cleaned, Grid, Nested, Pair, Point, Scalars
from test_codegen_c import build, corpus

from sharedbox import SharedBox, SharedStream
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
}

BOXES = [pytest.param(cls, id=cls.__name__) for cls in EXPECTED]


@pytest.fixture(scope="module")
def program(tmp_path_factory: pytest.TempPathFactory) -> Path:
    folder = tmp_path_factory.mktemp("roundtrip")
    built = build(corpus(), folder, "roundtrip")
    assert built.returncode == 0, built.stdout + built.stderr
    return next(folder.rglob("roundtrip.exe" if os.name == "nt" else "roundtrip"))


def run(
    program: Path, mode: str, type_name: str, name: str
) -> subprocess.CompletedProcess[str]:
    return subprocess.run(
        [program, mode, type_name, name], capture_output=True, text=True, check=False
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
    [(Point, "point"), (Pair, "pair"), (Cleaned, "cleaned")],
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
