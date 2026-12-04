---
icon: lucide/arrow-up-circle
---

# How to migrate from 0.12

Python code written for `sharedbox` 0.12 runs unchanged on the next
release, but the boxes and streams it creates do not open in a process
that runs 0.12. Both releases write a version into the first line of every
segment, and each refuses the version the other writes. C and C++ code that
names the old version constants needs a small change as well.

## Run one release in every process

A process of 0.12 and a process of this release cannot share a
[box](../explanation/glossary.md#box) or a
[stream](../explanation/glossary.md#stream). Whichever opens the other's
segment raises
[`SchemaMismatchError`][sharedbox.SchemaMismatchError]. The error of this
release names the release that made the segment:

```text
segment 'mailbox' was created by sharedbox 0.12 or earlier, which this release cannot open
```

So upgrade every Python process that uses a name together, and every C or
C++ program built against the headers of `sharedbox` as well, because a
program compiled against the 0.12 headers refuses a segment this release
creates. A segment that 0.12 left behind is not read in place. Stop the
processes that hold it, remove it with
[`SharedBox.unlink`][sharedbox.SharedBox.unlink] or
`SharedStream.unlink`, and create it again
with this release.

## Replace the removed C++ names

Every kind of segment now carries one format version, `layout_major` and
`layout_minor`, in place of a core version and a layout version for its
kind. The constants `sharedbox::core_major`, `sharedbox::core_minor`,
`sharedbox::stream_layout_major` and `sharedbox::stream_layout_minor` are
gone. `sharedbox::layout_major` and `sharedbox::layout_minor` remain, name
the format version for boxes and streams alike, and are 2 and 0 now.

The first line of a segment, `sharedbox::common_header`, changed with them.
Its members `core_major`, `core_minor`, `kind_major` and `kind_minor` are
now `layout_major` and `layout_minor`, followed by a reserved `uint32_t`.
Code that reads the line with `sharedbox::inspect` compares one version
where it compared two:

```cpp
// 0.12
const auto line = sharedbox::inspect(name);
const bool known = line && line->core_major == sharedbox::core_major &&
                   line->kind_major == sharedbox::stream_layout_major;

// this release
const auto line = sharedbox::inspect(name);
const bool known = line && line->layout_major == sharedbox::layout_major;
```

The error that `status::layout` carries in `error::found` is now
`layout_major << 16 | layout_minor`. The `layout_major` and `layout_minor`
of an `sbx_handle` hold the format version, so a box and a stream of the
same release report the same pair. The inline namespace is now
`sharedbox::v4`; code that writes `sharedbox::handle` needs no change.

## Pass only the major to `max_version`

[`__sharedbox_box__`][sharedbox.SharedBox.__sharedbox_box__] and
[`__sharedbox_stream__`][sharedbox.SharedStream.__sharedbox_stream__]
compare the major of `max_version` with the segment's and ignore its
minor. A consumer that passed `(3, 3)` for a box or `(1, 5)` for a stream
now passes the pair its header implements, which
`sharedbox::python::take_box` and `take_stream` already do. A call with
`(2, 0)` works for both kinds, and any other major raises `BufferError`.
