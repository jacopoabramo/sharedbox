---
icon: lucide/code
---

# Errors

| Class | Base | Raised when |
| --- | --- | --- |
| [`SegmentExistsError`][sharedbox.SegmentExistsError] | `FileExistsError` | creating a [box](../../explanation/glossary.md#box) or a [stream](../../explanation/glossary.md#stream) under a name that is already taken |
| [`SegmentNotFoundError`][sharedbox.SegmentNotFoundError] | `FileNotFoundError` | attaching to, or unlinking on Linux, a name with no [segment](../../explanation/glossary.md#segment), whether it holds a box or a stream; attaching to shared memory that does not become a box or a stream within 1 s |
| [`SchemaMismatchError`][sharedbox.SchemaMismatchError] | `TypeError` | attaching, or unpickling a box, with a class whose [identity](../../explanation/glossary.md#identity) or [fields](../../explanation/glossary.md#field) differ from the creator's; a segment of another core or layout major version; a segment whose magic this version does not know, which another version of `sharedbox` made or which is not a `sharedbox` segment; a box field or stream item that is, or holds, a value of a kind this version cannot read; unpickling after the box was created again; attaching a stream with another item type than the creator's; a lossless reader finding that the sender overwrote an item it had not read |
| [`KindMismatchError`][sharedbox.KindMismatchError] | `SchemaMismatchError` | attaching a box to a name that holds a stream, or a stream to a name that holds a box |
| [`RequestError`][sharedbox.RequestError] | `Exception` | waiting on a request whose handler raised, whose server stopped while handling it, or whose answer four later answers replaced |
| [`RequestRefused`][sharedbox.RequestRefused] | `Exception` | raised by a request handler to refuse a request, which fails for its caller and leaves no log record |
| [`RequestSupersededError`][sharedbox.RequestSupersededError] | `RequestError` | waiting on a request that a later request replaced before the server took it |
| [`ServerExitedError`][sharedbox.ServerExitedError] | `RequestError` | waiting on a request whose server's process ended |
| [`AlreadyServedError`][sharedbox.AlreadyServedError] | `RuntimeError` | serving an [attribute](../../explanation/glossary.md#attribute) that a live process serves already, this one included |
| [`BoxClosedError`][sharedbox.BoxClosedError] | `ValueError` | using a box after `close()`, or waiting for its lock while another thread closes it |
| [`LockTimeoutError`][sharedbox.LockTimeoutError] | `TimeoutError` | a read or write waits for a write in progress for longer than `lock_timeout` |
| [`BrokenReferenceError`][sharedbox.BrokenReferenceError] | `LookupError` | reading a [reference field](../../explanation/glossary.md#reference-field), or `snapshot(follow=True)`, when the box it refers to was removed or created again since it was assigned |
| [`UnknownBoxClassError`][sharedbox.UnknownBoxClassError] | `TypeError` | reading a reference field, or `snapshot(follow=True)`, when no class this process has defined has the stored box's [schema hash](../../explanation/glossary.md#schema-hash) |
| [`MetadataFullError`][sharedbox.MetadataFullError] | `RuntimeError` | adding [metadata](../../explanation/glossary.md#metadata) to a box or stream created without room for it, or by a version of `sharedbox` without metadata; adding a version to a stream while an item still in its ring was sent under the version the add would let go |
| [`MetadataGoneError`][sharedbox.MetadataGoneError] | `LookupError` | reading a [metadata version](../../explanation/glossary.md#metadata-version) that the box or stream no longer holds, or never held; reading a reader's metadata when the version its last item was sent under is gone |
| [`WouldBlock`][sharedbox.WouldBlock] | `Exception` | a `_nowait` call on a [stream](../../explanation/glossary.md#stream) finds nothing to receive or no room to send |
| [`EndOfStream`][sharedbox.EndOfStream] | `Exception` | receiving from a stream whose sender closed or died after every item was received; asking for the sender of a stream that has ended |
| [`ReaderReleased`][sharedbox.ReaderReleased] | `Exception` | receiving on a lossless reader that a sender opened with `on_full="release"` stopped waiting for; the reader goes on at the newest item, see [released reader](../../explanation/glossary.md#released-reader) |
| [`ItemGoneError`][sharedbox.ItemGoneError] | `LookupError` | fetching an item of a [stream](../../explanation/glossary.md#stream) that the ring no longer holds, because the sender wrote a later item over it |
| [`StreamBusyError`][sharedbox.StreamBusyError] | `RuntimeError` | asking for the sender of a stream while another live sender exists |
| [`StreamClosedError`][sharedbox.StreamClosedError] | `ValueError` | using a stream, sender or reader after `close()`, or waiting in one that is closed meanwhile |
| [`WaiterSlotsFullError`][sharedbox.WaiterSlotsFullError] | `RuntimeError` | opening a reader of a [stream](../../explanation/glossary.md#stream) that has `max_readers` readers open or no free [waiter slot](../../explanation/glossary.md#waiter-slot); a box never raises it and checks for changes once a second instead |

::: sharedbox.AlreadyServedError
    options:
      show_root_heading: true

::: sharedbox.BoxClosedError
    options:
      show_root_heading: true

::: sharedbox.BrokenReferenceError
    options:
      show_root_heading: true

::: sharedbox.KindMismatchError
    options:
      show_root_heading: true

::: sharedbox.LockTimeoutError
    options:
      show_root_heading: true

::: sharedbox.MetadataFullError
    options:
      show_root_heading: true

::: sharedbox.MetadataGoneError
    options:
      show_root_heading: true

::: sharedbox.RequestError
    options:
      show_root_heading: true

::: sharedbox.RequestRefused
    options:
      show_root_heading: true

::: sharedbox.RequestSupersededError
    options:
      show_root_heading: true

::: sharedbox.SchemaMismatchError
    options:
      show_root_heading: true

::: sharedbox.SegmentExistsError
    options:
      show_root_heading: true

::: sharedbox.SegmentNotFoundError
    options:
      show_root_heading: true

::: sharedbox.ServerExitedError
    options:
      show_root_heading: true

::: sharedbox.UnknownBoxClassError
    options:
      show_root_heading: true

::: sharedbox.WaiterSlotsFullError
    options:
      show_root_heading: true

::: sharedbox.EndOfStream
    options:
      show_root_heading: true

::: sharedbox.ItemGoneError
    options:
      show_root_heading: true

::: sharedbox.ReaderReleased
    options:
      show_root_heading: true

::: sharedbox.StreamBusyError
    options:
      show_root_heading: true

::: sharedbox.StreamClosedError
    options:
      show_root_heading: true

::: sharedbox.WouldBlock
    options:
      show_root_heading: true
