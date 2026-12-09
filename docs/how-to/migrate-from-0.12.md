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
the argument of `stream::create`, the removal of `handle::waiters()`, the
header word that records a stream's sender, the size of the table entries,
the offsets inside a record and the members of four header structs.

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
owner word at offset 152, `sender`, holds both: `pid << 32 | gen << 8 |
state`. Its upper 32 bits are the pid of the owner's process, the next 24
count the claims of the record that holds the word, and the low 8 bits are
its state, which is free (0), claiming (1), owned (2) or freeing (3), and
for the sender alone also ended (4), once the stream has ended. The members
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

## Read 16-byte entries and the new offsets

A field table entry is now 16 bytes where 0.12 used 8, and so is every entry
inside a description. The `sharedbox::stored_field` of 0.12 held a
`std::uint32_t offset` and one word, `capacity_and_kind`, with the kind in
its top 8 bits. The struct of 0.13, declared in `core.hpp`, has the members
`offset`, `size`, `kind`, `align_log2`, `reserved` and `extra`. The kind has
its own byte now, and `extra` holds what the low 24 bits held: the capacity
of a `str`, `bytes` or `decimal`, or for a kind from 64 on the offset of the
description. `size` and `align_log2` are new, and give the bytes the value
takes and its alignment. Code that reads an entry through the struct changes
like this:

```cpp
// 0.12
const std::uint8_t kind = entry.capacity_and_kind >> sharedbox::kind_shift;
const std::uint32_t capacity = entry.capacity_and_kind & sharedbox::capacity_mask;

// 0.13
const std::uint8_t kind = entry.kind;
const std::uint32_t capacity = entry.extra;
```

The C function `sbx_field_desc` keeps its signature, and `kind` is still the
field's kind code. What `desc` points to is the field's description, which
has the same 8-byte head and a body that follows the new rules. Each entry
in the body is a 16-byte `stored_field`, so C code that walks the bytes
steps 16 at a time and reads an entry's kind at its byte 8, its offset in
bytes 0 to 3 and its capacity or description offset in bytes 12 to 15. The
body of a list, set or dict has 4 zero bytes between its capacity and its
first entry, and the flags byte of an `attr` no longer carries the timed
bit, 1, because every attribute value is timed. The
[Layout](../reference/segment-layout.md#layout) section of the segment
layout lists the entry, and
[Descriptions](../reference/segment-layout.md#descriptions) every body.

The offsets inside a record moved as well. 0.13 places the fields of a box,
and the members of a record or tuple, in the order the class declares them,
each at the next multiple of its own alignment, as a C compiler places the
members of a struct, where 0.12 sorted them by descending alignment. A
`str`, `bytes` or `Decimal` now takes `round_up(4 + capacity, 4)` bytes, and
a `MaxShape` array takes `round_up(64 + data, 64)`, with `data` the bytes of
its maximum shape. Code that hard-codes an offset or a size therefore reads
the wrong bytes of a segment that 0.13 made. Code that opens a box by name
reads each field's offset from the field table and needs no change. A header
generated with `python -m sharedbox.codegen` holds the new offsets once you
generate it again, so run the generator and build against the new file; see
[How to generate a header for C++](generate-a-header-for-cpp.md).
`sharedbox::text_bytes<Capacity>` returns the rounded size, and the set and
dict helpers (`set_add`, `dict_put` and the others) return `status::range`
for a `str` or `bytes` element, key or value of any other size, so code that
builds those bytes by hand pads them to the rounded size.

## Replace the changed structs

Four structs of the headers have new members: `sharedbox::waiter_slot`,
`sharedbox::reader_entry`, `sharedbox::header` (a box's header) and
`sharedbox::stream_header`. Each keeps its size, so code that copies one
still compiles, but code that names a removed member stops compiling, and
code that reads the mapping at a fixed offset reads another word. The
[Layout](../reference/segment-layout.md#layout) and
[Stream layout](../reference/segment-layout.md#stream-layout) sections of
the segment layout describe each struct member by member.

A waiter slot and a reader entry now have one 64-bit `owner` word in place
of an `owner_pid`, of the form the stream's `sender` word has (see
[Read the end of a stream](#read-the-end-of-a-stream-through-streamended)).
A free slot has state 0 where 0.12 had a pid of 0. The start time and the
pid namespace of the owner stay in their own words, now
called `start` and `pidns`.
[Waiter slots](../reference/segment-layout.md#waiter-slots) gives the rules
for claiming and freeing one.

| `waiter_slot` of 0.12 (offset) | 0.13 (offset) |
| --- | --- |
| `owner_start` (0) | `start` (8) |
| `owner_pidns` (8) | `pidns` (16) |
| `owner_pid` (16) | the upper 32 bits of `owner` (0) |
| `interrupt` (20) | `interrupt` (28) |
| `asleep_on` (24), an offset | `asleep_on` (24), a guard word of `gen` and `index` |
| `reserved` (28) | removed |

| `reader_entry` of 0.12 (offset) | 0.13 (offset) |
| --- | --- |
| `owner_start` (8) | `start` (16) |
| `owner_pidns` (16) | `pidns` (24) |
| `owner_pid` (24) | the upper 32 bits of `owner` (8) |
| `mode` (28), the read mode | `mode` (32), a guard word of `gen` and the mode |
| `release_mark` (32), `release_pid` (40) | removed |
| `reserved` (44), 20 bytes | `reserved` (36), 28 bytes |

`position` stays at offset 0 of a reader entry. The sender no longer marks
a reader it may release: a lossless reader whose `position` is below the
header's `release_floor` does not hold the sender back, whoever it is. Code
that reads these members changes like this:

```cpp
// 0.12
const std::uint32_t pid = entry.owner_pid;
const auto mode = static_cast<sharedbox::read_mode>(entry.mode);

// 0.13
const std::uint32_t pid = entry.owner >> 32;
const auto mode = static_cast<sharedbox::read_mode>(entry.mode & 0xff);
```

The header of a box lost two members, which are now reserved and zero:
`waiters` at offset 80, the count that `handle::waiters()` returned, and
`tail` at offset 100, which held the offset of the field table and was
always 128. Every other member of `sharedbox::header` is where it was.

In `sharedbox::stream_header`, the offsets `readers`, `slots` and `types`, at
80, 88 and 96, are gone, because a stream does not store where its parts
start. Open computes them from `capacity`, `slot_size`, `max_readers` and
`types_size`: the reader table at 256, the waiter slots after it, the slots
at the next multiple of 64 and the description table after the slots. Code
that read one of the three takes the offset from that rule. The 8 bytes at
96 are reserved. `item_entry` at 108, a `std::uint32_t`, is now `item` at 80,
a 16-byte `stored_field`, as the section on `stream::create` above shows,
and the `sender` word replaces two members, as
[Read the end of a stream](#read-the-end-of-a-stream-through-streamended)
shows. The 4-byte `waiters`
at 204 is part of `reserved4`, which is now 52 bytes long. Every other
member keeps its name and offset.

`sharedbox::type_ref`, the type of a field or member, gained a `capacity`
member between `alignment` and `node`, so code that builds one with
positional aggregate initialisation needs the new member.
