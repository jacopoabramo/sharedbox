"""Send sharedbox stream items from a C++ thread, at a rate a shared box sets."""

import importlib
from typing import TYPE_CHECKING, Any

from ._types import Sample, Settings

if TYPE_CHECKING:
    from ._producer import Producer

__all__ = ["Producer", "Sample", "Settings"]


def __getattr__(name: str) -> Any:
    """Import the extension on first use, so the header generator can import this package before it exists."""
    if name == "Producer":
        return importlib.import_module("._producer", __name__).Producer
    raise AttributeError(f"module {__name__!r} has no attribute {name!r}")
