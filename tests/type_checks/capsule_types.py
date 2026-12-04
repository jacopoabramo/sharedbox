import sys
from typing import assert_type

from sharedbox import SharedBox, SharedStream, SupportsSharedBox, SupportsSharedStream

if sys.version_info >= (3, 13):
    from types import CapsuleType
else:
    from typing_extensions import CapsuleType


class Motor(SharedBox):
    position: float


def box_capsule(box: Motor, other: SupportsSharedBox) -> None:
    assert_type(box.__sharedbox_box__(), CapsuleType)
    assert_type(box.__sharedbox_box__(max_version=(2, 0)), CapsuleType)
    assert_type(other.__sharedbox_box__(max_version=None), CapsuleType)


def stream_capsule(stream: SharedStream[int], other: SupportsSharedStream) -> None:
    assert_type(stream.__sharedbox_stream__(), CapsuleType)
    assert_type(stream.__sharedbox_stream__(max_version=(2, 0)), CapsuleType)
    assert_type(other.__sharedbox_stream__(max_version=None), CapsuleType)
