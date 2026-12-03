from __future__ import annotations

import ctypes
import dataclasses
import datetime
import enum
import gc
import hashlib
import importlib.metadata
import os
import shutil
import subprocess
import sys
from collections.abc import Callable
from pathlib import Path
from typing import TYPE_CHECKING, Annotated, Any

import numpy as np
import pytest

import sharedbox
from sharedbox import (
    Attr,
    BoundedDict,
    BoundedSet,
    BoxClosedError,
    Capacity,
    DType,
    MaxShape,
    Setting,
    Shape,
    SharedBox,
    SharedStream,
    StreamClosedError,
    SupportsSharedBox,
    SupportsSharedStream,
    Timed,
    attr,
    get_schema_hash,
)
from sharedbox._native import LAYOUT_VERSION

if TYPE_CHECKING:
    if sys.version_info >= (3, 13):
        from types import CapsuleType
    else:
        from typing_extensions import CapsuleType

CONSUMER = Path(__file__).parent / "cpp" / "consumer"
# PyCapsule_SetName keeps the pointer, so the name must outlive the capsule.
USED_NAME = b"used_sharedbox_box"
SBX_E_RANGE = -9


class Frame(SharedBox):
    exposure: float = 0.0
    count: int = 0


class Handle(ctypes.Structure):
    """``sbx_handle`` from sharedbox_c.h."""

    _fields_ = [
        ("layout_major", ctypes.c_uint16),
        ("layout_minor", ctypes.c_uint16),
        ("handle_version", ctypes.c_uint32),
        ("base", ctypes.c_void_p),
        ("size", ctypes.c_uint64),
        ("name", ctypes.c_char_p),
        ("release", ctypes.c_void_p),
        ("private_data", ctypes.c_void_p),
    ]


get_pointer = ctypes.pythonapi.PyCapsule_GetPointer
get_pointer.restype = ctypes.c_void_p
get_pointer.argtypes = [ctypes.py_object, ctypes.c_char_p]
set_name = ctypes.pythonapi.PyCapsule_SetName
set_name.restype = ctypes.c_int
set_name.argtypes = [ctypes.py_object, ctypes.c_char_p]
get_name = ctypes.pythonapi.PyCapsule_GetName
get_name.restype = ctypes.c_char_p
get_name.argtypes = [ctypes.py_object]


def handle_of(capsule: object, name: bytes = b"sharedbox_box") -> Handle:
    return Handle.from_address(get_pointer(capsule, name))


@pytest.fixture(scope="session")
def consumer_build(tmp_path_factory: pytest.TempPathFactory) -> Path:
    cmake = shutil.which("cmake")
    if cmake is None:
        if os.environ.get("SHAREDBOX_REQUIRE_C_CONSUMER"):
            pytest.fail("building the C consumer needs cmake")
        pytest.skip("building the C consumer needs cmake")
    build = tmp_path_factory.mktemp("consumer")
    prefix = Path(sharedbox.get_include()).parent
    # The installed package's major.minor, which its config version file must accept.
    version = ".".join(importlib.metadata.version("sharedbox").split(".")[:2])
    subprocess.run(
        [
            cmake,
            "-S",
            str(CONSUMER),
            "-B",
            str(build),
            f"-DCMAKE_PREFIX_PATH={prefix}",
            f"-DSHAREDBOX_VERSION={version}",
            f"-DPython_EXECUTABLE={sys.executable}",
        ],
        check=True,
    )
    subprocess.run([cmake, "--build", str(build), "--config", "Release"], check=True)
    return build


@pytest.fixture(scope="session")
def pyconsumer(consumer_build: Path) -> ctypes.PyDLL:
    pattern = "pyconsumer.dll" if sys.platform == "win32" else "libpyconsumer.so"
    library = ctypes.PyDLL(str(next(consumer_build.rglob(pattern))))
    library.py_read_int.restype = ctypes.py_object
    library.py_read_int.argtypes = [ctypes.py_object, ctypes.c_uint64, ctypes.c_uint16]
    library.py_send_ints.restype = ctypes.py_object
    library.py_send_ints.argtypes = [
        ctypes.py_object,
        ctypes.c_uint64,
        ctypes.c_int64,
        ctypes.c_uint32,
        ctypes.c_double,
    ]
    return library


@pytest.fixture(scope="session")
def consumer(consumer_build: Path) -> ctypes.CDLL:
    pattern = "consumer.dll" if sys.platform == "win32" else "libconsumer.so"
    library = ctypes.CDLL(str(next(consumer_build.rglob(pattern))))
    library.consumer_take.restype = ctypes.c_void_p
    library.consumer_take.argtypes = [ctypes.c_void_p, ctypes.c_uint64]
    library.consumer_read_int.restype = ctypes.c_int
    library.consumer_read_int.argtypes = [
        ctypes.c_void_p,
        ctypes.c_uint16,
        ctypes.POINTER(ctypes.c_int64),
    ]
    library.consumer_write_int.restype = ctypes.c_int
    library.consumer_write_int.argtypes = [
        ctypes.c_void_p,
        ctypes.c_uint16,
        ctypes.c_int64,
    ]
    library.consumer_read_datetime.restype = ctypes.c_int
    library.consumer_read_datetime.argtypes = [
        ctypes.c_void_p,
        ctypes.c_uint16,
        ctypes.POINTER(ctypes.c_int64),
        ctypes.POINTER(ctypes.c_int16),
    ]
    library.consumer_read_position.restype = ctypes.c_int
    library.consumer_read_position.argtypes = [
        ctypes.c_void_p,
        ctypes.c_uint16,
        ctypes.POINTER(ctypes.c_uint16),
    ]
    library.consumer_read_float32.restype = ctypes.c_int
    library.consumer_read_float32.argtypes = [
        ctypes.c_void_p,
        ctypes.c_uint16,
        ctypes.POINTER(ctypes.c_float),
    ]
    library.consumer_take_stream.restype = ctypes.c_void_p
    library.consumer_take_stream.argtypes = [
        ctypes.c_void_p,
        ctypes.POINTER(ctypes.c_int),
    ]
    library.consumer_send_ints.restype = ctypes.c_int
    library.consumer_send_ints.argtypes = [
        ctypes.c_void_p,
        ctypes.c_int64,
        ctypes.c_uint32,
        ctypes.c_double,
    ]
    library.consumer_receive_ints.restype = ctypes.c_int
    library.consumer_receive_ints.argtypes = [
        ctypes.c_void_p,
        ctypes.POINTER(ctypes.c_int64),
        ctypes.c_uint32,
        ctypes.c_double,
    ]
    library.consumer_set_add_twice.restype = ctypes.c_int
    library.consumer_set_add_twice.argtypes = [
        ctypes.c_void_p,
        ctypes.c_uint16,
        ctypes.c_int8,
        ctypes.POINTER(ctypes.c_int),
        ctypes.POINTER(ctypes.c_int),
    ]
    library.consumer_set_erase.restype = ctypes.c_int
    library.consumer_set_erase.argtypes = [
        ctypes.c_void_p,
        ctypes.c_uint16,
        ctypes.c_int8,
        ctypes.POINTER(ctypes.c_int),
        ctypes.POINTER(ctypes.c_int),
        ctypes.POINTER(ctypes.c_int),
    ]
    library.consumer_dict_ops.restype = ctypes.c_int
    library.consumer_dict_ops.argtypes = [
        ctypes.c_void_p,
        ctypes.c_uint16,
        ctypes.c_int16,
        ctypes.POINTER(ctypes.c_size_t),
        ctypes.POINTER(ctypes.c_int),
        ctypes.POINTER(ctypes.c_int),
    ]
    library.consumer_release_stream.restype = None
    library.consumer_release_stream.argtypes = [ctypes.c_void_p]
    library.consumer_release.restype = None
    library.consumer_release.argtypes = [ctypes.c_void_p]
    return library


def test_get_include_holds_the_headers() -> None:
    """Check that get_include points to a folder with every sharedbox header and the C source."""
    folder = Path(sharedbox.get_include()) / "sharedbox"
    for name in (
        "core.hpp",
        "box.hpp",
        "sharedbox.hpp",
        "python.hpp",
        "sharedbox_c.h",
        "sharedbox_c.cpp",
    ):
        assert (folder / name).is_file()


def test_the_capsule_holds_a_handle_on_the_box(unique_name: str) -> None:
    """Check that the capsule's handle reports the layout version, size, name and segment start of the box."""
    with Frame.create(unique_name, 0.5, 3) as box:
        capsule = box.__sharedbox_box__()
        handle = handle_of(capsule)
        assert (handle.layout_major, handle.layout_minor, handle.handle_version) == (
            *LAYOUT_VERSION,
            1,
        )
        assert handle.size == box._segment._size
        assert handle.name == unique_name.encode()
        assert ctypes.string_at(handle.base, 8) == b"SBX_BOX_"


def test_an_unused_capsule_outlives_close_and_unlink(unique_name: str) -> None:
    """Check that the memory behind a capsule stays readable after the box is closed and unlinked."""
    box = Frame.create(unique_name, 0.5, 3)
    capsule = box.__sharedbox_box__(max_version=LAYOUT_VERSION)
    handle = handle_of(capsule)
    box.close()
    Frame.unlink(unique_name)
    assert ctypes.string_at(handle.base, 8) == b"SBX_BOX_"
    del capsule, handle
    gc.collect()


def test_requests_the_box_cannot_meet_are_refused(unique_name: str) -> None:
    """Check that the capsule request refuses a newer major version and a stream, and a closed box raises BoxClosedError."""
    with Frame.create(unique_name) as box:
        with pytest.raises(BufferError, match="major version 4"):
            box.__sharedbox_box__(max_version=(4, 0))
        with pytest.raises(NotImplementedError, match="stream"):
            box.__sharedbox_box__(stream=True)
    with pytest.raises(BoxClosedError):
        box.__sharedbox_box__()


def test_the_stream_capsule_holds_a_handle_on_the_stream(unique_name: str) -> None:
    """Check that the stream capsule's handle reports the stream's layout version, name and segment start."""
    with SharedStream.create(int, unique_name, capacity=2) as stream:
        capsule = stream.__sharedbox_stream__()
        handle = handle_of(capsule, b"sharedbox_stream")
        assert (handle.layout_major, handle.layout_minor, handle.handle_version) == (
            *stream._native.layout_version,
            1,
        )
        assert handle.name == unique_name.encode()
        assert ctypes.string_at(handle.base, 8) == b"SBX_STRM"


def test_an_unused_stream_capsule_outlives_close_and_unlink(unique_name: str) -> None:
    """Check that the memory behind a stream capsule stays readable after the stream is closed and unlinked."""
    stream = SharedStream.create(int, unique_name, capacity=2)
    capsule = stream.__sharedbox_stream__()
    handle = handle_of(capsule, b"sharedbox_stream")
    stream.close()
    SharedStream.unlink(unique_name)
    assert ctypes.string_at(handle.base, 8) == b"SBX_STRM"
    del capsule, handle
    gc.collect()


def test_requests_the_stream_cannot_meet_are_refused(unique_name: str) -> None:
    """Refuse another major and unknown keywords, accept the stream's own version, and raise StreamClosedError once closed."""
    with SharedStream.create(int, unique_name, capacity=2) as stream:
        major, minor = stream._native.layout_version
        with pytest.raises(BufferError, match=f"major version {major + 1}"):
            stream.__sharedbox_stream__(max_version=(major + 1, 0))
        stream.__sharedbox_stream__(max_version=(major, minor))
        with pytest.raises(NotImplementedError, match="sender"):
            stream.__sharedbox_stream__(sender=True)
    with pytest.raises(StreamClosedError):
        stream.__sharedbox_stream__()


def test_a_stream_of_a_newer_minor_meets_this_version(unique_name: str) -> None:
    """Accept this version's max_version for a stream whose header names a newer minor."""
    with SharedStream.create(int, unique_name, capacity=2) as stream:
        major, minor = stream._native.layout_version
        capsule = stream.__sharedbox_stream__()
        # kind_minor of the common line, at offset 14.
        ctypes.c_uint16.from_address(
            handle_of(capsule, b"sharedbox_stream").base + 14
        ).value = minor + 1
        with SharedStream.attach(int, unique_name) as again:
            assert again._native.layout_version == (major, minor)
            again.__sharedbox_stream__(max_version=(major, minor))


@pytest.mark.parametrize(
    ("item", "needed"),
    [(int, 4), (tuple[int, Timed[int]], 5), (Timed[int], 5)],
)
def test_a_minor_older_than_the_stream_needs_is_refused(
    unique_name: str, item: object, needed: int
) -> None:
    """Refuse a max_version minor below the oldest whose readers open the stream, and accept that one."""
    with SharedStream.create(item, unique_name, capacity=2) as stream:
        with pytest.raises(BufferError, match=f"needs layout 1.{needed} or newer"):
            stream.__sharedbox_stream__(max_version=(1, needed - 1))
        stream.__sharedbox_stream__(max_version=(1, needed))


class Bytes(SharedBox):
    small: Annotated[list[np.uint8], Capacity(4)]


class Image(SharedBox):
    image: Annotated[np.ndarray, MaxShape((4, 4)), DType("uint8")]


@pytest.mark.parametrize(
    ("cls", "values", "needed"),
    [
        (Frame, (), 0),
        (Bytes, ([1],), 1),
        (Image, (np.zeros((2, 2), np.uint8),), 3),
    ],
)
def test_a_minor_older_than_the_box_needs_is_refused(
    unique_name: str, cls: type[SharedBox], values: tuple[object, ...], needed: int
) -> None:
    """Refuse a max_version minor below the oldest whose readers open the box, and accept that one."""
    with cls.create(unique_name, *values) as box:
        if needed > 0:
            with pytest.raises(BufferError, match=f"needs layout 3.{needed} or newer"):
                box.__sharedbox_box__(max_version=(3, needed - 1))
        box.__sharedbox_box__(max_version=(3, needed))


def test_a_c_library_keeps_the_box_after_close_and_unlink(
    unique_name: str, consumer: ctypes.CDLL
) -> None:
    """Check that a C library can read and write a box it took from the capsule, refuses a wrong schema hash and keeps working after close and unlink."""
    count = Frame.__layout__.by_name["count"].index
    value = ctypes.c_int64()
    box = Frame.create(unique_name, 0.5, 3)
    capsule = box.__sharedbox_box__()
    schema = Frame.__layout__.schema_hash
    mismatched = box.__sharedbox_box__()
    other_schema = consumer.consumer_take(
        get_pointer(mismatched, b"sharedbox_box"), schema ^ 1
    )
    assert not other_schema
    # Only the schema check rejects a handle after sbx_import has taken it from the capsule.
    assert handle_of(mismatched).release is None
    del mismatched
    taken = consumer.consumer_take(get_pointer(capsule, b"sharedbox_box"), schema)
    assert taken
    assert set_name(capsule, USED_NAME) == 0
    assert consumer.consumer_read_int(taken, count, ctypes.byref(value)) == 0
    assert value.value == 3
    other = Frame.attach(unique_name)
    box.close()
    del capsule
    gc.collect()
    assert consumer.consumer_write_int(taken, count, 9) == 0
    assert other.count == 9
    other.close()
    Frame.unlink(unique_name)
    assert consumer.consumer_read_int(taken, count, ctypes.byref(value)) == 0
    assert value.value == 9
    consumer.consumer_release(taken)


class Weighing(SharedBox):
    grams: np.float32 = np.float32(1.5)


USED_STREAM_NAME = b"used_sharedbox_stream"


def take_stream(consumer: ctypes.CDLL, capsule: object) -> int:
    code = ctypes.c_int()
    taken: int | None = consumer.consumer_take_stream(
        get_pointer(capsule, b"sharedbox_stream"), ctypes.byref(code)
    )
    assert taken, code.value
    assert set_name(capsule, USED_STREAM_NAME) == 0
    return taken


def test_python_receives_what_a_cpp_library_sends(
    unique_name: str, consumer: ctypes.CDLL
) -> None:
    """Receive in Python the items a C++ library sends through the stream it took from the capsule."""
    with SharedStream.create(int, unique_name, capacity=4) as stream:
        reader = stream.reader(mode="lossless")
        taken = take_stream(consumer, stream.__sharedbox_stream__())
        assert consumer.consumer_send_ints(taken, 7, 3, 1.0) == 0
        assert [reader.receive(timeout=1.0) for _ in range(3)] == [7, 8, 9]
        consumer.consumer_release_stream(taken)


def test_a_cpp_library_receives_what_python_sends_after_close_and_unlink(
    unique_name: str, consumer: ctypes.CDLL
) -> None:
    """Receive in C++ the items Python sent, after the Python stream is closed and unlinked."""
    stream = SharedStream.create(int, unique_name, capacity=4)
    taken = take_stream(consumer, stream.__sharedbox_stream__())
    sender = stream.sender()
    sender.send(4)
    sender.send(5)
    stream.close()
    SharedStream.unlink(unique_name)
    received = (ctypes.c_int64 * 2)()
    assert consumer.consumer_receive_ints(taken, received, 2, 1.0) == 0
    assert list(received) == [4, 5]
    consumer.consumer_release_stream(taken)


def test_a_cpp_library_sends_after_close_and_unlink(
    unique_name: str, consumer: ctypes.CDLL
) -> None:
    """Send from a C++ library after the Python stream is closed and unlinked, and receive through a second capsule."""
    stream = SharedStream.create(int, unique_name, capacity=4)
    sending = take_stream(consumer, stream.__sharedbox_stream__())
    receiving = take_stream(consumer, stream.__sharedbox_stream__())
    stream.close()
    SharedStream.unlink(unique_name)
    assert consumer.consumer_send_ints(sending, 20, 2, 1.0) == 0
    received = (ctypes.c_int64 * 2)()
    assert consumer.consumer_receive_ints(receiving, received, 2, 1.0) == 0
    assert list(received) == [20, 21]
    consumer.consumer_release_stream(sending)
    consumer.consumer_release_stream(receiving)


def test_a_cpp_library_gets_no_second_sender(
    unique_name: str, consumer: ctypes.CDLL
) -> None:
    """Refuse the sender to a C++ library while Python holds it."""
    with SharedStream.create(int, unique_name, capacity=4) as stream:
        stream.sender()
        taken = take_stream(consumer, stream.__sharedbox_stream__())
        assert consumer.consumer_send_ints(taken, 1, 1, 1.0) == -13
        consumer.consumer_release_stream(taken)


def test_a_box_capsule_is_not_a_stream(unique_name: str, consumer: ctypes.CDLL) -> None:
    """Refuse a box capsule's handle as a stream and leave it to the box capsule to release."""
    with Frame.create(unique_name) as box:
        capsule = box.__sharedbox_box__()
        code = ctypes.c_int()
        taken = consumer.consumer_take_stream(
            get_pointer(capsule, b"sharedbox_box"), ctypes.byref(code)
        )
        assert not taken
        assert code.value == -11
        assert handle_of(capsule).release is not None
        del capsule
        gc.collect()


def test_a_c_library_reads_a_float32(unique_name: str, consumer: ctypes.CDLL) -> None:
    """Read a float32 field from C through sbx_read_float32."""
    value = ctypes.c_float()
    with Weighing.create(unique_name) as box:
        capsule = box.__sharedbox_box__()
        taken = consumer.consumer_take(
            get_pointer(capsule, b"sharedbox_box"), Weighing.__layout__.schema_hash
        )
        assert taken
        assert set_name(capsule, USED_NAME) == 0
        try:
            assert consumer.consumer_read_float32(taken, 0, ctypes.byref(value)) == 0
        finally:
            consumer.consumer_release(taken)
    assert value.value == 1.5
    Weighing.unlink(unique_name)


class Level(enum.Enum):
    LOW = 1
    HIGH = 2


class Shot(SharedBox):
    taken: datetime.datetime = datetime.datetime(
        2026, 1, 2, 3, 4, tzinfo=datetime.timezone(datetime.timedelta(hours=1))
    )
    level: Level = Level.HIGH


def test_a_c_library_reads_a_datetime_and_an_enum(
    unique_name: str, consumer: ctypes.CDLL
) -> None:
    """Check that a C library reads a datetime as UTC microseconds with its offset, and an enum as its member's position."""
    layout = Shot.__layout__
    with Shot.create(unique_name) as box:
        capsule = box.__sharedbox_box__()
        taken = consumer.consumer_take(
            get_pointer(capsule, b"sharedbox_box"), layout.schema_hash
        )
        assert taken
        assert set_name(capsule, USED_NAME) == 0
        micros, offset, position = ctypes.c_int64(), ctypes.c_int16(), ctypes.c_uint16()
        when = layout.by_name["taken"].index
        assert (
            consumer.consumer_read_datetime(
                taken, when, ctypes.byref(micros), ctypes.byref(offset)
            )
            == 0
        )
        epoch = datetime.datetime(1970, 1, 1, tzinfo=datetime.UTC)
        assert micros.value == (box.taken - epoch) // datetime.timedelta(microseconds=1)
        assert offset.value == 60
        assert (
            consumer.consumer_read_position(
                taken, layout.by_name["level"].index, ctypes.byref(position)
            )
            == 0
        )
        assert position.value == 1
        consumer.consumer_release(taken)
    Shot.unlink(unique_name)


class Drawer(SharedBox):
    count: int
    ids: Annotated[BoundedSet[np.int8], Capacity(4)]
    marks: Annotated[BoundedDict[np.int16, bool], Capacity(2)]


def test_a_c_library_adds_an_element_to_a_set_once(
    unique_name: str, consumer: ctypes.CDLL
) -> None:
    """Add one element to a set from C twice through sbx_set_add, and refuse a field that is not a set."""
    layout = Drawer.__layout__
    first, second = ctypes.c_int(), ctypes.c_int()
    with Drawer.create(unique_name, 0, frozenset({np.int8(1)}), {}) as box:
        capsule = box.__sharedbox_box__()
        taken = consumer.consumer_take(
            get_pointer(capsule, b"sharedbox_box"), layout.schema_hash
        )
        assert taken
        assert set_name(capsule, USED_NAME) == 0
        ids = layout.by_name["ids"].index
        assert (
            consumer.consumer_set_add_twice(
                taken, ids, 7, ctypes.byref(first), ctypes.byref(second)
            )
            == 0
        )
        assert (first.value, second.value) == (1, 0)
        assert box.ids == frozenset({np.int8(1), np.int8(7)})
        assert 7 in box.ids
        not_a_set = layout.by_name["count"].index
        assert (
            consumer.consumer_set_add_twice(
                taken, not_a_set, 7, ctypes.byref(first), ctypes.byref(second)
            )
            == SBX_E_RANGE
        )
        consumer.consumer_release(taken)
    Drawer.unlink(unique_name)


def test_a_c_library_finds_and_erases_in_a_set_and_a_dict(
    unique_name: str, consumer: ctypes.CDLL
) -> None:
    """Search and erase in a set and a dict from C through the other sbx_set_* and sbx_dict_* calls."""
    layout = Drawer.__layout__
    before, erased, after = ctypes.c_int(), ctypes.c_int(), ctypes.c_int()
    slot = ctypes.c_size_t()
    ids = frozenset({np.int8(1), np.int8(7)})
    with Drawer.create(unique_name, 0, ids, {}) as box:
        capsule = box.__sharedbox_box__()
        taken = consumer.consumer_take(
            get_pointer(capsule, b"sharedbox_box"), layout.schema_hash
        )
        assert taken
        assert set_name(capsule, USED_NAME) == 0
        assert (
            consumer.consumer_set_erase(
                taken,
                layout.by_name["ids"].index,
                7,
                ctypes.byref(before),
                ctypes.byref(erased),
                ctypes.byref(after),
            )
            == 0
        )
        assert (before.value, erased.value, after.value) == (1, 1, 0)
        assert box.ids == frozenset({np.int8(1)})
        assert (
            consumer.consumer_dict_ops(
                taken,
                layout.by_name["marks"].index,
                300,
                ctypes.byref(slot),
                ctypes.byref(erased),
                ctypes.byref(after),
            )
            == 0
        )
        assert (slot.value, erased.value, after.value) == (1, 1, 0)
        assert dict(box.marks) == {301: True}
        consumer.consumer_release(taken)
    Drawer.unlink(unique_name)


class Offered:
    """Hand out a capsule of the object it wraps and remember the request."""

    def __init__(self, target: SupportsSharedBox) -> None:
        self.target = target
        self.capsule: CapsuleType | None = None
        self.max_version: tuple[int, int] | None = None

    def __sharedbox_box__(
        self, max_version: tuple[int, int] | None = None
    ) -> CapsuleType:
        self.max_version = max_version
        self.capsule = self.target.__sharedbox_box__(max_version)
        return self.capsule


def test_take_box_reads_a_field(unique_name: str, pyconsumer: ctypes.PyDLL) -> None:
    """Read a field of a box taken with take_box, which asked for the header's layout version."""
    with Frame.create(unique_name, 0.5, 3) as box:
        offered = Offered(box)
        count = Frame.__layout__.by_name["count"].index
        assert pyconsumer.py_read_int(offered, Frame.__layout__.schema_hash, count) == 3
        assert offered.max_version == LAYOUT_VERSION
        assert get_name(offered.capsule) == USED_NAME


def test_take_box_refuses_an_object_without_the_dunder(
    pyconsumer: ctypes.PyDLL,
) -> None:
    """Raise TypeError naming the type of an object that offers no box."""
    with pytest.raises(TypeError, match="expected a box, got object"):
        pyconsumer.py_read_int(object(), 0, 0)


def test_take_box_refuses_another_schema(
    unique_name: str, pyconsumer: ctypes.PyDLL
) -> None:
    """Raise TypeError naming both hashes when the box has another schema, and use up the capsule."""
    with Frame.create(unique_name, 0.5, 3) as box:
        offered = Offered(box)
        schema = Frame.__layout__.schema_hash
        with pytest.raises(
            TypeError, match=f"expected schema {schema ^ 1:#x}, got {schema:#x}"
        ):
            pyconsumer.py_read_int(offered, schema ^ 1, 0)
        assert get_name(offered.capsule) == USED_NAME


def test_take_box_keeps_no_reference(
    unique_name: str, pyconsumer: ctypes.PyDLL
) -> None:
    """Leave the reference count of the object unchanged after a call that succeeds and one that fails."""
    with Frame.create(unique_name, 0.5, 3) as box:
        offered = Offered(box)
        schema = Frame.__layout__.schema_hash
        before = sys.getrefcount(offered)
        pyconsumer.py_read_int(offered, schema, 0)
        with pytest.raises(TypeError):
            pyconsumer.py_read_int(offered, schema ^ 1, 0)
        assert sys.getrefcount(offered) == before


class OfferedStream:
    """Hand out a capsule of the stream it wraps and remember the request."""

    def __init__(self, target: SupportsSharedStream) -> None:
        self.target = target
        self.capsule: CapsuleType | None = None
        self.max_version: tuple[int, int] | None = None

    def __sharedbox_stream__(
        self, max_version: tuple[int, int] | None = None
    ) -> CapsuleType:
        self.max_version = max_version
        self.capsule = self.target.__sharedbox_stream__(max_version)
        return self.capsule


INT_STREAM_SCHEMA = int.from_bytes(
    hashlib.sha256(b"stream|int:8").digest()[:8], "little"
)
# A capsule renamed to one of these keeps the pointer, so the name must outlive it.
STREAM_NAME = b"sharedbox_stream"
BOX_NAME = b"sharedbox_box"


def test_take_stream_sends_to_python(
    unique_name: str, pyconsumer: ctypes.PyDLL
) -> None:
    """Send items from C++ through a stream taken with take_stream, which asked for the header's version."""
    with SharedStream.create(int, unique_name, capacity=4) as stream:
        reader = stream.reader(mode="lossless")
        offered = OfferedStream(stream)
        pyconsumer.py_send_ints(offered, INT_STREAM_SCHEMA, 7, 3, 1.0)
        assert [reader.receive(timeout=1.0) for _ in range(3)] == [7, 8, 9]
        assert offered.max_version == stream._native.layout_version
        assert get_name(offered.capsule) == USED_STREAM_NAME


def test_take_stream_lets_a_closed_stream_raise(
    unique_name: str, pyconsumer: ctypes.PyDLL
) -> None:
    """Pass the StreamClosedError of a closed stream's dunder through take_stream."""
    stream = SharedStream.create(int, unique_name, capacity=4)
    stream.close()
    with pytest.raises(StreamClosedError):
        pyconsumer.py_send_ints(stream, INT_STREAM_SCHEMA, 0, 1, 1.0)


def test_take_stream_cannot_open_a_box(
    unique_name: str, pyconsumer: ctypes.PyDLL
) -> None:
    """Raise ValueError for a box's handle offered as a stream, and leave the capsule its name and release."""
    with Frame.create(unique_name, 0.5, 3) as box:
        capsule = box.__sharedbox_box__()
        assert set_name(capsule, STREAM_NAME) == 0

        class Forged:
            def __sharedbox_stream__(
                self, max_version: tuple[int, int] | None = None
            ) -> CapsuleType:
                return capsule

        with pytest.raises(ValueError, match="cannot open the stream: status -11"):
            pyconsumer.py_send_ints(Forged(), INT_STREAM_SCHEMA, 0, 1, 1.0)
        assert get_name(capsule) == STREAM_NAME
        assert handle_of(capsule, STREAM_NAME).release is not None
        # The capsule's destructor releases the handle only under a box capsule's name.
        assert set_name(capsule, BOX_NAME) == 0


class Raising:
    """A box whose dunder fails with an AttributeError of its own."""

    def __sharedbox_box__(
        self, max_version: tuple[int, int] | None = None
    ) -> CapsuleType:
        raise AttributeError("inside the dunder")


def test_take_box_passes_on_an_attribute_error_of_the_dunder(
    pyconsumer: ctypes.PyDLL,
) -> None:
    """Pass on an AttributeError the dunder raises instead of reporting a missing dunder."""
    with pytest.raises(AttributeError, match="inside the dunder"):
        pyconsumer.py_read_int(Raising(), 0, 0)


def test_get_schema_hash_is_what_take_box_and_take_stream_compare(
    unique_name: str, pyconsumer: ctypes.PyDLL
) -> None:
    """Take a box and a stream with the hashes get_schema_hash returns."""
    with Frame.create(unique_name, 0.5, 3) as box:
        count = Frame.__layout__.by_name["count"].index
        assert pyconsumer.py_read_int(box, get_schema_hash(Frame), count) == 3
    with SharedStream.create(int, unique_name + "s", capacity=4) as stream:
        reader = stream.reader(mode="lossless")
        pyconsumer.py_send_ints(stream, get_schema_hash(int), 7, 1, 1.0)
        assert reader.receive(timeout=1.0) == 7


def test_get_schema_hash_keeps_the_documented_value() -> None:
    """Return the hash the how-to page documents for Parcel, so compiled consumers keep working."""

    class Parcel(SharedBox, identity="post/parcel/1"):
        weight: float = 0.5
        count: int = 0

    assert get_schema_hash(Parcel) == 0x223E63B5A4E2EE25


def stored_hash(capsule: object, name: bytes) -> int:
    """Read the schema hash a segment's header stores, at offset 16 of its first line."""
    return ctypes.c_uint64.from_address(handle_of(capsule, name).base + 16).value


@dataclasses.dataclass(frozen=True)
class Point:
    x: float
    y: float


ITEM_TYPES = [
    int,
    float,
    bool,
    np.float32,
    Annotated[str, Capacity(8)],
    Annotated[list[int], Capacity(4)],
    Point,
    tuple[int, float],
    Timed[float],
    int | None,
    Annotated[np.ndarray, Shape((2, 3)), DType("float64")],
    Annotated[np.ndarray, MaxShape((4,)), DType("uint8")],
]


@pytest.mark.parametrize("item", ITEM_TYPES, ids=repr)
def test_get_schema_hash_of_an_item_type_is_what_its_stream_stores(
    unique_name: str, item: object
) -> None:
    """Return, for every kind of item type, the hash a stream of that item writes into its header."""
    with SharedStream.create(item, unique_name, capacity=2) as stream:
        capsule = stream.__sharedbox_stream__()
        assert get_schema_hash(item) == stored_hash(capsule, STREAM_NAME)


class Labelled(SharedBox, identity="tests/labelled/1"):
    value: int = 0


class Linked(SharedBox):
    other: Frame | None = None


class Reported(SharedBox):
    temperature: Attr[float] = attr()


class Pictured(SharedBox):
    image: Annotated[np.ndarray, Shape((2, 2)), DType("uint8")] = np.zeros(
        (2, 2), np.uint8
    )


class Stamped(SharedBox):
    reading: Timed[float] = Timed(0.0, 0)


@pytest.mark.parametrize(
    "cls",
    [Frame, Labelled, Linked, Reported, Stamped, Pictured],
    ids=lambda c: c.__name__,
)
def test_get_schema_hash_of_a_box_class_is_what_its_box_stores(
    unique_name: str, cls: type[SharedBox]
) -> None:
    """Return, for every kind of box class, the hash its box writes into its header."""
    with cls.create(unique_name) as box:
        capsule = box.__sharedbox_box__()
        assert get_schema_hash(cls) == stored_hash(capsule, BOX_NAME)


@pytest.mark.parametrize(
    "make",
    [
        lambda box, stream: box,
        lambda box, stream: stream,
        lambda box, stream: stream.sender(),
        lambda box, stream: stream.reader(),
        lambda box, stream: SharedStream.attach(tuple[int, float], stream.name),
    ],
    ids=["box", "stream", "sender", "reader", "attached stream"],
)
def test_get_schema_hash_of_an_object_is_that_of_its_type(
    unique_name: str, make: Callable[[Frame, SharedStream[Any, Any]], object]
) -> None:
    """Give a box, a stream, its ends and an attached stream their type's hash, open and closed."""
    item = tuple[int, float]
    with (
        Frame.create(unique_name) as box,
        SharedStream.create(item, unique_name + "s", capacity=4) as stream,
    ):
        obj = make(box, stream)
        expected = get_schema_hash(Frame if obj is box else item)
        assert get_schema_hash(obj) == expected
        obj.close()  # type: ignore[attr-defined]
        assert get_schema_hash(obj) == expected


@pytest.mark.parametrize(
    ("obj", "message"),
    [
        (Attr[int], "Attr"),
        (Setting[int], "Setting"),
        (str, "Capacity"),
        (Frame | None, "Frame"),
        (tuple[int, str], r"^tuple\[int, str\]\[1\]: unsupported"),
        (object(), "unsupported"),
        (SharedBox, "pass a SharedBox subclass"),
    ],
    ids=[
        "Attr",
        "Setting",
        "str",
        "box reference",
        "generic alias",
        "object",
        "SharedBox",
    ],
)
def test_get_schema_hash_refuses_what_is_neither_a_box_nor_an_item(
    obj: object, message: str
) -> None:
    """Raise TypeError, naming the problem, for an object that is neither a box nor an item type a stream can carry."""
    with pytest.raises(TypeError, match=message):
        get_schema_hash(obj)
