---
icon: lucide/arrow-up-circle
---

# How to migrate from 0.12

`sharedbox` 0.13 writes a new version into every
[segment](../explanation/glossary.md#segment), the block of shared memory
that holds one [box](../explanation/glossary.md#box) or
[stream](../explanation/glossary.md#stream). The version is the number in
the segment's first line that a reader checks before it opens the segment.
0.12 and 0.13
write different numbers and each refuses the other's, so a process of 0.12
cannot open a box or stream that a process of 0.13 made, nor the reverse.

Python code written for 0.12 runs unchanged on 0.13. What changes is which
processes may share a name and, for C and C++ code, the version constants,
the argument of `stream::create`, the removal of `handle::waiters()` and
the header word that records a stream's sender.

## Run one release in every process

A process of 0.12 and a process of 0.13 cannot share a box or a stream.
Whichever opens the other's segment raises
[`SchemaMismatchError`][sharedbox.SchemaMismatchError]. The error of 0.13
names the release that made the segment:

```text
segment 'mailbox' was created by sharedbox 0.12 or earlier, which this release cannot open
```

So upgrade every Python process that uses a name together, and rebuild
every C or C++ program that includes the headers of `sharedbox`, because a
program built against the 0.12 headers refuses a segment that 0.13 creates.
A segment that 0.12 left behind is not read in place. Stop the processes
that hold it, remove it with
[`SharedBox.unlink`][sharedbox.SharedBox.unlink] or
`SharedStream.unlink`, and create it again with 0.13.

## Replace the removed C++ names

Every kind of segment now carries one format version, a major and a minor
number stored in its first line, in place of a core version and a layout
version for its kind. The constants `sharedbox::core_major`,
`sharedbox::core_minor`, `sharedbox::stream_layout_major` and
`sharedbox::stream_layout_minor` are gone. `sharedbox::layout_major` and
`sharedbox::layout_minor` remain, and they now hold the format version of
boxes and streams alike: 2 and 0 in 0.13.

The first line of a segment is the 64-byte struct `sharedbox::common_header`,
and it changed with the constants. Its members `core_major`, `core_minor`,
`kind_major` and `kind_minor` are now `layout_major` and `layout_minor`,
followed by a reserved `uint32_t`. Code that reads the line with
`sharedbox::inspect`, which copies a segment's first line without opening
it, compares one version where it compared two:

```cpp
// 0.12
const auto line = sharedbox::inspect(name);
const bool known = line && line->core_major == sharedbox::core_major &&
                   line->kind_major == sharedbox::stream_layout_major;

// 0.13
const auto line = sharedbox::inspect(name);
const bool known = line && line->layout_major == sharedbox::layout_major;
```

When `sharedbox::handle::open` or `sharedbox::stream::open` refuses a
segment for its version, the `error` it returns has `status::layout`, and
its `found` member is now `layout_major << 16 | layout_minor`. A C
consumer sees the same pair in the `layout_major` and `layout_minor` of the
`sbx_handle`, the struct that `__sharedbox_box__` and `__sharedbox_stream__`
hand over in a capsule (a Python object that carries a C pointer from one
extension module to another), so a box and a stream of one release report
the same pair. The C++ names also live in an inline namespace, one that
`sharedbox::` reaches without writing it, and that namespace is now
`sharedbox::v4`. Code that writes `sharedbox::handle` needs no change.

## Pass only the major to `max_version`

A C or C++ library that accepts a box or a stream is a consumer of the
capsule that [`__sharedbox_box__`][sharedbox.SharedBox.__sharedbox_box__]
or [`__sharedbox_stream__`][sharedbox.SharedStream.__sharedbox_stream__]
returns. Both methods take a `max_version` argument, the `(major, minor)`
version the consumer supports, and they now compare only its major with the
segment's. A consumer that passed `(3, 3)` for a box or `(1, 5)` for a
stream passes `(2, 0)` for both kinds now, and any other major raises
`BufferError`. A consumer that calls `sharedbox::python::take_box` or
`take_stream` needs no change, because they pass the version of the headers
they were built with.

## Pass the stream item to `stream::create` as an entry

A stream's item is described the way a box field is, by an entry: a
`sharedbox::stored_field` that gives where the value starts, its kind, and
the bytes and alignment it takes. In 0.13 every entry is 16 bytes, and
`sharedbox::stream::create` takes the item's entry. In 0.12 it took a
`std::uint32_t` word: the kind in the top 8 bits, and in the low 24 the
capacity or the offset of the item's description in the description
table. The constants `sharedbox::kind_shift` and `sharedbox::capacity_mask`
that built that word are gone.

Write the kind in `kind` and the capacity or description offset in
`extra`. The offset is 0 and the span can stay 0, because `create` fills
in `size` and `align_log2` from the kind and the description:

```cpp
// 0.12
const std::uint32_t item = 64u | std::uint32_t{sharedbox::kind_str} << sharedbox::kind_shift;
auto made = sharedbox::stream::create(name, types, item, 8, 2, schema_hash);

// 0.13
sharedbox::stored_field item{};
item.kind = sharedbox::kind_str;
item.extra = 64;
auto made = sharedbox::stream::create(name, types, item, 8, 2, schema_hash);
```

For a kind without a capacity, such as `kind_int`, `extra` stays 0. A
size you give is checked: `create` returns `status::range` when it differs
from the one the kind takes.

## Drop `handle::waiters()`

`sharedbox::handle::waiters()` returned how many of a box's
[waiter slots](../explanation/glossary.md#waiter-slot) were claimed, a
count that 0.12 kept in the box's header. A segment of 0.13 keeps no such
count, so the method is gone and nothing replaces it. Code that called it,
for example to log how many processes watch a box, drops the call. The
header word it read is gone from both a box and a stream: the
[box header](../reference/segment-layout.md#layout) has `reserved0` in its
place and the [stream header](../reference/segment-layout.md#stream-layout)
`reserved4`.

## Read the end of a stream through `stream::ended()`

In 0.12 a stream's header recorded its sender in two words: `sender_pid`
at offset 152, and `state` at offset 156, which held
`sharedbox::stream_ended` once the stream had ended. In 0.13 one 64-bit
word at offset 152, `sender`, holds both. Its upper 32 bits are the pid of
the sender's process, the next 24 count the claims of the sender, and the
low 8 bits are a state, which is 4 once the stream has ended. The members
`sender_pid` and `state` of `sharedbox::stream_header` are gone, and so are
the constants `sharedbox::stream_open` and `sharedbox::stream_ended`.

Code that read those members calls the methods of `sharedbox::stream`
instead, which read the word for it:

```cpp
// 0.12
auto *header = static_cast<sharedbox::stream_header *>(st.base());
const bool ended = header->state == sharedbox::stream_ended;
const std::uint32_t pid = header->sender_pid;

// 0.13
const bool ended = st.ended();
const std::uint32_t pid = st.sender_pid();
```

A program that reads the mapping without the headers loads the
little-endian `uint64_t` at offset 152 with acquire ordering: the stream
has ended when its low 8 bits are 4, and the sender's pid is the word
shifted right by 32.
