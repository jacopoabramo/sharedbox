---
icon: lucide/file-text
---

# Segment layout

This page is the full contract for how a box and a stream are stored in
shared memory: the names of the objects, every byte of the mapping, and the
steps every process follows to read, write, send, receive and wait. You
need it if you write code that opens a box without `sharedbox.hpp`, or if
you change `sharedbox` itself;
to understand the ideas first, read
[How a box is stored](../explanation/how-a-box-is-stored.md).
`include/sharedbox/core.hpp`, `include/sharedbox/box.hpp` and
`include/sharedbox/stream.hpp` implement this contract, and the Python
extension runs on the first two.

It describes one format version, which every kind of segment carries. It
opens no segment that `sharedbox` 0.12 or earlier wrote, which carried a
core version and a layout version for its kind; see
[Versioning rules](#versioning-rules).

## Goal

C++ and C code can use a sharedbox box, both as an extension loaded in a
Python process and as a standalone program with no Python, without linking
a library that sharedbox ships. The layout and protocols below are
versioned, and a header-only C++20 library implements them.

## Decisions

| Topic | Decision | Not taken |
| --- | --- | --- |
| Model | the Arrow PyCapsule Interface; the closest analogue is `ArrowArrayStream`, a live handle rather than a one-shot transfer | numpy's `__array_struct__` |
| Scope | every segment starts with the same first line; the box and the stream are the kinds implemented, and the C functions cover the box only; every kind's capsule holds the same versioned handle struct, and the kind comes from the capsule name and the segment's magic | a kind field in the handle struct |
| Contract | a documented memory layout plus a header-only reference implementation | a compiled C library; definitions only |
| Language | the C++20 headers `core.hpp` and `box.hpp`, which `sharedbox.hpp` includes, namespace `sharedbox` | a C99 header with `static inline` functions |
| Atomics | `std::atomic_ref` on plain integer fields | wrappers over compiler intrinsics; C11 `<stdatomic.h>` |
| C interface | a minimal `sharedbox_c.h`, whose functions call `sharedbox.hpp`, in one `.cpp` file the consumer compiles | a static library in the wheel; a C implementation of the protocols |
| Dunder and capsule | `__sharedbox_box__`, capsule `"sharedbox_box"`; `__sharedbox_stream__`, capsule `"sharedbox_stream"` | `_c_` in the name, which reads as "implemented in C" |
| Negotiation | DLPack's `max_version`; the consumer renames the capsule `"used_sharedbox_box"` or `"used_sharedbox_stream"`; other keywords raise `NotImplementedError`, as in Arrow | none |
| Object names | `SBX:` + box name + suffix, for every object | the bare box name; names stored in the header |
| Windows scope | `Local\` only | `Global\` (see Out of scope) |
| Versioning | one format version for every kind, with a major that refuses and a minor that opens and ignores what it does not know | a version for each kind; exact match; flag masks |
| Capsule lifetime | the handle maps the segment again from the box's OS handle | sharing the box's mapping and keeping the box alive |
| Schema identity | `identity=` class keyword, default `module.qualname`; it enters the schema hash and names the box; `handle::create` is available to other languages | the Python module path written into other languages; open-only for other languages |
| Distribution | headers in the wheel, `sharedbox.get_include()` and a CMake config | a vcpkg port or a headers-only wheel |

## Names

Every OS object of a box is named from the box name:

| Object | Linux | Windows |
| --- | --- | --- |
| mapping | `shm_open("/SBX:<name>")`, seen as `/dev/shm/SBX:<name>` | `CreateFileMappingW(INVALID_HANDLE_VALUE, ..., L"Local\\SBX:<name>")` |
| wake word | inside the mapping, no name | not used |
| waiter slot `i` | inside the mapping, no name | auto-reset event `Local\SBX:<name>#w<i>` |

- A name is one or more segments of `[A-Za-z0-9_-]` joined by `:`, such as
  `office-3:sorting:letters`, up to 240 characters. A segment is never
  empty, so a name neither starts nor ends with `:` and has no `::`. `.` is
  reserved for a later `name.field` address, and `#` for the waiter event
  suffix. Every function that takes a name returns `status::range` for one
  that breaks these rules. The longest Windows object name, `Local\SBX:`
  (10 characters), a 240-character name and `#w4095` (6), is 256
  characters, under the 260-character limit on object names. On Linux the
  file name `SBX:` plus the name is 244 bytes, under the 255 of
  `NAME_MAX`.
- The default name of a class is 16 hex digits of SHA-256 over its identity
  (see Schema identity). Without an `identity=` keyword the identity is
  `module.qualname`, with `__mp_main__` counted as `__main__`.
- Linux: the mapping is created with `O_CREAT | O_EXCL | O_RDWR` and mode
  `0600`; a name that exists gives `status::exists`. `unlink()` calls
  `shm_unlink`.
- Windows: the mapping is backed by the page file. `CreateFileMappingW`
  reporting `ERROR_ALREADY_EXISTS` means the name is taken: the creator
  closes its handle and gives `status::exists`. `ERROR_INVALID_HANDLE`, an
  object of another kind under the name, gives `status::exists` too.
  `unlink()` does nothing; the OS frees the mapping with its last handle.

## Layout

The first 64 bytes of every segment, whatever its kind, are the common
line: the same fields at the same offsets, so a process can tell what it has
found before it knows how to read it. A box then adds a second line and the
rest of its mapping. The mapping holds, from offset 0:

```text
offset 0     common line       64 bytes, one cache line (every kind)
offset 64    box line          64 bytes, one cache line
offset 128   field table       field_count x 16 bytes
             (zero padding up to a multiple of 64)
             write counts      field_count x 64 bytes, see Write counts below
             waiter slots      waiter_slots x 32 bytes
             description table types_size bytes, 8-aligned
             (zero padding up to a multiple of 64)
record       record            record_size bytes, 64-byte aligned
             (zero padding up to a multiple of 64)
metadata     metadata area     metadata_size bytes; only when metadata is not 0
             (zero padding up to a multiple of 4096)
```

No structure has implicit padding: gaps are explicit `pad` and `reserved`
members, and `static_assert`s in `core.hpp` and `box.hpp` pin each
structure's `sizeof`, `alignof` and every `offsetof`, and that it is
standard-layout and trivially copyable.

```cpp
struct common_header {              // sharedbox::common_header, 64 bytes
    uint64_t magic;                 //  0  one per kind; written last, with release ordering
    uint16_t layout_major;          //  8  the format version, 2
    uint16_t layout_minor;          // 10  0
    uint32_t reserved0;             // 12  zero
    uint64_t schema_hash;           // 16
    uint64_t create_id;             // 24  random at create, never 0
    uint64_t creator_start;         // 32  creator's start time, see Liveness
    uint64_t creator_pidns;         // 40  creator's pid namespace; 0 on Windows
    uint32_t creator_pid;           // 48
    uint16_t waiter_slots;          // 52  1 to 4096
    uint16_t reserved1;             // 54  zero
    uint64_t size;                  // 56  mapping size in bytes
};

struct header {                     // sharedbox::header, 128 bytes
    common_header common;           //  0
    // line 1: the words writes and waits change, then geometry written once
    uint64_t seq;                   // 64  sequence lock: even when free, odd while writing
    uint32_t writer_pid;            // 72  holder of the write lock, 0 if none
    uint32_t wake_word;             // 76  futex word (Linux)
    uint32_t reserved0;             // 80  zero
    uint32_t sleepers;              // 84  threads inside a wait on this box
    uint16_t field_count;           // 88  1 to 256
    uint16_t reserved1;             // 90  zero
    uint32_t record_size;           // 92
    uint32_t record;                // 96  offset of the record
    uint32_t reserved2;             // 100 zero
    uint32_t types_size;            // 104 bytes of the description table
    uint32_t metadata_size;         // 108 bytes of the metadata area, 0 for none
    uint64_t metadata;              // 112 offset of the metadata area, 0 for none
    uint64_t metadata_head;         // 120 the newest metadata version, 0 for none
};
```

The common line is written once at creation. Line 1 starts with the words
that writes and waits change (`seq`, `writer_pid`, `wake_word` and
`sleepers`), so a write touches one header line, then holds geometry
written once at creation, bytes 88 to 119, and ends with `metadata_head`,
which each added metadata version changes. Attach copies the common line
and bytes 88 to 119, never the changing words, and uses only the copy.

The metadata fields use the last spare bytes of line 1, so only `reserved0`
(four bytes), `reserved1` (two) and `reserved2` (four) are left. A reader
accepts a mapping larger than its geometry needs (see Attach), which lets
a later minor version add after the metadata area. There is one header per
box, and readers and writers touch only line 1. The waiter slots, not the
header, are the large part of the tail, and `max_waiters` sizes them.
Worked example, a box with an `int`, a `float` and a `bool` and the
default 64 waiter slots: header 128, field table 48, padding 16, write
counts 192 (three lines, as Write counts below says), waiter slots 2048,
record 24 (the Python side
rounds a record up to a multiple of 8): 2456 bytes used, one 4 KiB page. A box
with three fields and 64 slots stays in one page up to about 1.7 KB of record
(4096 - 2432 = 1664).

- Version: bytes 8 to 11 hold the
  [format version](#versioning-rules), `layout_major` and `layout_minor`,
  and bytes 12 to 15 are zero. The version counts the
  segment format and is not tied to the package version.
- Magic: `SBX_BOX_` for a box and `SBX_STRM` for a stream, each read as a
  little-endian `u64`. The magic names the kind, so attach checks it first.
  A box opens only a box, and a stream only a stream (see Stream layout).
- Field table entry, 16 bytes. Every entry has this shape, in the field
  table, inside a description body and as a stream's item:

  ```cpp
  struct stored_field {             // sharedbox::stored_field
      uint32_t offset;              //  0  from the start of the record or of the value holding it
      uint32_t size;                //  4  bytes the value takes, padding included
      uint8_t  kind;                //  8  the kind code
      uint8_t  align_log2;          //  9  the value's alignment is 1 << align_log2, at most 64
      uint16_t reserved;            // 10  zero
      uint32_t extra;               // 12  see below
  };
  ```

  `extra` is the capacity of a `str`, `bytes` or `decimal`, the offset of
  the description in the table for a kind from 64 on, and 0 for every other
  kind. The size and the alignment are the entry's span; Kind codes gives
  them for each kind.
- Offsets are the creator's choice. The Python side places fields, and the
  members of a record or tuple, in declared order, each at the first
  multiple of its alignment after the one before it, as a C compiler
  places a struct's members; another creator may place them differently.
  Attachers read field offsets from the field table and never compute
  them, so a box created elsewhere with its own field offsets reads
  correctly from Python as long as the field order, names, kinds and
  capacities match, which the schema hash checks. Member offsets are part
  of the description table, which Python compares byte for byte with the
  class's, so the members of a described type must sit where Python puts
  them.
- Write counts: one `u64` per field, incremented under the write lock. Each
  count is the first 8 bytes of its own 64-byte line, and the first line
  starts at the first multiple of 64 after the field table.
- Metadata: a box created without a metadata area has `metadata` and
  `metadata_size` 0. Otherwise `metadata` is the first multiple of 64 at or
  after the end of the record, `metadata + metadata_size` is at most
  2^32 - 4096, and the area is laid out as Metadata describes.
- Waiter slot, 32 bytes:

  ```cpp
  struct waiter_slot {              // sharedbox::waiter_slot
      uint64_t owner;               // 0   owner word: pid << 32 | gen << 8 | state
      uint64_t start;               // 8   owner's start time, see Liveness; 0 until stamped
      uint64_t pidns;               // 16  owner's pid namespace, see Liveness; 0 on Windows
      uint32_t asleep_on;           // 24  guard word: gen << 8 | index of the sleeper count; 0 = none
      uint32_t interrupt;           // 28  set by interrupt(), cleared by the waiter
  };
  ```

- A `ref` field refers to another box, which keeps its own segment. Its
  capacity is always 256:

  ```cpp
  struct box_ref {                  // sharedbox::box_ref
      uint64_t create_id;           // 0   the box's create_id; 0 = empty
      uint64_t schema_hash;         // 8   the box's schema_hash
      char     name[240];           // 16  its name, NUL-padded; ends at the first NUL or at 240
  };
  ```

  An empty reference is 256 zero bytes. A non-empty one always has a
  nonzero `create_id`, since create never draws 0. It is written under the
  referring box's sequence lock like any other field. A reader that
  attaches the named box compares its `create_id` with the stored one to
  tell it from a box created again under the same name.

### Kind codes

| code | kind | entry's `extra` | size, alignment |
| --- | --- | --- | --- |
| 0 | bool | 0 | 1, 1 |
| 1 | int | 0 | 8, 8 |
| 2 | float | 0 | 8, 8 |
| 3 | str | capacity | `round_up(4 + capacity, 4)`, 4 |
| 4 | bytes | capacity | `round_up(4 + capacity, 4)`, 4 |
| 5 | ref | 0 | 256, 8 |
| 6 | complex | 0 | 16, 8 |
| 7 | date | 0 | 4, 4 |
| 8 | time | 0 | 16, 8 |
| 9 | datetime | 0 | 16, 8 |
| 10 | timedelta | 0 | 12, 4 |
| 11 | uuid | 0 | 16, 1 |
| 12 | decimal | capacity | `round_up(4 + capacity, 4)`, 4 |
| 13 | int8 | 0 | 1, 1 |
| 14 | int16 | 0 | 2, 2 |
| 15 | int32 | 0 | 4, 4 |
| 16 | uint8 | 0 | 1, 1 |
| 17 | uint16 | 0 | 2, 2 |
| 18 | uint32 | 0 | 4, 4 |
| 19 | uint64 | 0 | 8, 8 |
| 20 | float16 | 0 | 2, 2 |
| 21 | float32 | 0 | 4, 4 |
| 22 | complex64 | 0 | 8, 4 |
| 23 | datetime64 | 0 | 8, 8 |
| 64 | enum | description offset | 2, 2 |
| 65 | flag | description offset | 8, 8 |
| 66 | literal | description offset | 2, 2 |
| 67 | optional | description offset | from the description |
| 68 | union | description offset | from the description |
| 69 | record | description offset | from the description |
| 70 | tuple | description offset | from the description |
| 71 | list | description offset | from the description |
| 72 | set | description offset | from the description |
| 73 | dict | description offset | from the description |
| 74 | array | description offset | data size, 64 |
| 75 | max_array | description offset | `round_up(64 + data size of the maximum shape, 64)`, 64 |
| 76 | attr | description offset | from the description |
| 77 | timed | description offset | from the description |

A value of a kind the reader does not know, a field or a member at any
depth, is opened as opaque bytes of its entry's span, and its description,
if it has one, is never read.

Every size is a multiple of its alignment except an array's, which is its
data at alignment 64. A `str`, `bytes` or `decimal` takes its 4-byte length
and its capacity, rounded up to a multiple of 4, and a `max_array` takes its
64-byte shape line and the data of its maximum shape, rounded up to a
multiple of 64. The bytes after the capacity of a `str`, `bytes` or
`decimal`, and after the data of a `max_array`, are padding that no write
sets. The capacity stays the limit a write checks, and the entry's `extra`
carries it.

### Encodings

Little-endian.

- `bool`: 1 byte, `0x00` or `0x01`.
- `int`: 8 bytes, signed.
- `float`: 8 bytes, IEEE 754 double.
- `str`, `bytes`: `u32` length, then up to `capacity` bytes (UTF-8 for
  `str`), then padding up to the size.
- `ref`: 256 bytes, as `box_ref` above.
- `complex`: two `f64`, real then imaginary.
- `date`: `i32` `date.toordinal()`, 1 to 3652059.
- `time`: `i64` microseconds since midnight (wall time), `i16` UTC offset
  in minutes, `u8` flags (bit 0 naive, bit 1 fold), 5 reserved zero bytes.
- `datetime`: `i64` microseconds since 1970-01-01T00:00 (wall time if
  naive, UTC if aware), `i16` offset in minutes, `u8` flags as `time`, 5
  reserved zero bytes.
- `timedelta`: `i32` days, `i32` seconds, `i32` microseconds.
- `uuid`: `UUID.bytes`, in network byte order.
- `decimal`: `u32` length, then the text of `str(value)`, then padding up
  to the size.
- `int8` to `int32`: signed, two's complement, at their width; `uint8` to
  `uint64`: unsigned, at their width.
- `float16`: IEEE 754 binary16; `float32`: IEEE 754 binary32.
- `complex64`: two `f32`, real then imaginary.
- `datetime64`: `i64` nanoseconds since 1970-01-01T00:00 UTC, with
  `-2**63` for NaT.
- `enum`, `literal`: `u16` position; `flag`: `u64` bits.
- `optional`: a presence byte, padding to the member's alignment `A`, then
  the member; size `round_up(A + member size, A)`.
- `union`: a `u8` tag, padding to the largest member alignment `A`, then
  the member; size `round_up(A + largest member size, A)`.
- `record`, `tuple`: members at the offsets their entries give.
- `list`, `set`: `u32` length, padding to `max(4, A)`, then `capacity`
  slots of `round_up(element size, element alignment)` bytes, and padding
  that rounds the whole up to a multiple of `max(4, A)`.
- `dict`: as `list`, with a key and value pair as the slot: the key at 0,
  the value at `round_up(key size, value alignment)`.
- `array`: the elements in C order.
- `max_array`: a 64-byte line holding the `ndim` `u64` dimensions of the
  stored value, each from 0 to its maximum, then zero bytes; the elements
  follow at offset 64, packed in C order for the stored dimensions. The
  bytes after them, up to the room for the maximum shape and the padding to
  a multiple of 64, keep what an older
  item or write left there. A reader checks each dimension against its
  maximum before it copies any element. A dimension above it in a torn
  copy is retried like any torn copy; in a stable copy it makes the value
  corrupt.
- `timed`: the member at offset 0, then an `i64` timestamp in nanoseconds
  since 1970-01-01T00:00 UTC at `round_up(member size, 8)`; size
  `round_up(round_up(member size, 8) + 8, A)` with `A` the larger of the
  member's alignment and 8. The timestamp `-2**63` is the mark a write
  replaces (see "The timestamp of a timed value").
- `attr`: up to three parts in this order, each present only when the
  description's flags (see Descriptions) and value type `T` give it.
  1. The request part, with flag `request` (4). From offset 0, the request
     line `u64 sent`, `u64 taken` and `u64 answered`, then the server's
     `u64 start`, `u64 pidns`, `u32 pid` and 4 zero bytes, all 0 when none
     serves. The arguments follow from offset 48 in order, each at a
     multiple of its own alignment, and then, at `answers = round_up(end of
     the arguments, A_t)`, four answer entries of `stride` bytes. An entry
     is `u64 number`, `u32 status` (0 empty, 1 answered, 2 failed), `u32
     length` of the error text, the error text in 256 bytes of UTF-8, and
     the result, a `T`, at `result_at = round_up(272, alignment of T)`, or
     no result when `T` is absent. `A_t` is the larger of 8 and the
     alignment of `T` (8 with no `T`), `stride = round_up(result_at + size
     of T, A_t)`, and the part ends at `answers + 4 * stride`. "The
     request protocol" says how the steps use these bytes.
  2. The value part, when `T` is present, at `value_at = round_up(end of
     the request part, A_t)`, which is 0 without a request part: a `u64
     published`, the number of `attr_publish` steps since creation, which
     starts at 0; then `T` at `round_up(value_at + 8, alignment of T)`;
     then an `i64` timestamp in nanoseconds since 1970-01-01T00:00 UTC at
     `round_up(size of T, 8)` after `T`.
  3. The setpoint, with flag `settable` (2), a `T` at `setpoint_at =
     round_up(end of the value part, alignment of T)`.

  The field's alignment `A` is the largest of 8, `A_t` and, with a request
  part, every argument's alignment, and its size is the end of the last
  part rounded up to `A`. An `attr` with a value of `int` takes 24 bytes
  with no other part, 1200 with a request part taking one
  `int`, and 1208 with all three parts; one with a request part only takes
  1136 bytes. A step of the request protocol leaves the value part as it was;
  `attr_publish` leaves the request part as it was.

### Descriptions

The description table follows the waiter slots. Each description is an
8-byte head, `u8 kind`, `u8 flags` (zero, except for an `attr`),
`u16 count`, `u32 size`, a body, and zero padding to a multiple of 8. An
entry inside a body is a 16-byte `stored_field`, with the offset counted
from the start of the value; the bytes before the first entry of a body are
a multiple of 8, so every entry starts 8-aligned. A name is a `u16` length,
then UTF-8.

| kind | count | body |
| --- | --- | --- |
| enum | 1 to 65535 | `count` member names |
| flag | 1 to 64 | `count` members: a name, then `u64` bits |
| literal | 1 to 65535 | `count` values: a `u8` tag, then 0 None (nothing), 1 bool (`u8`), 2 int (`i64`), 3 str (a name), 4 bytes (`u32` length, then bytes), 5 enum member (a name) |
| optional | 1 | one entry |
| union | 2 to 255 | `count` entries; member `i` has tag `i` |
| record | 1 to 256 | `count` entries, then `count` member names |
| tuple | 1 to 256 | `count` entries |
| list, set | 1 | `u32` capacity, 4 zero bytes, then the element's entry |
| dict | 2 | `u32` capacity, 4 zero bytes, then the key's entry and the value's |
| array | 0 | `u8` DLPack code, `u8` bits, `u16` lanes (1), `u8` ndim (1 to 8), 3 zero bytes, then `ndim` `u64` dimensions |
| max_array | 0 | as `array`, the dimensions being the maximum ones |
| timed | 1 | one entry, at offset 0 |
| attr | value + arguments, 1 to 256 | `u16` argument count, 6 zero bytes, then the entry of `T` if there is one, then the arguments' entries, all with offsets from the field's start. The flags byte holds 2 for settable and 4 for a request part. |

Attach copies the table and checks it before using it: every description
is 8-aligned, inside the table, read once, after its parent and apart from
every other; nesting is at most 16 deep; counts are in the ranges above;
members lie inside their parent, aligned and apart; every size the
description implies is computed without overflow and matches the head; an
array's code is one of 0, 1, 2, 4, 5, 6, its bits a multiple of 8 and every
dimension at least 1. Every entry, top-level and member, has a zero
`reserved` and an `align_log2` of at most 6. An entry of a kind the reader
knows also has the size and alignment that kind's encoding gives, and an
`extra` of 0 unless the kind has a capacity or a description; a capacity
is 1 byte to 1 MiB for a `str`, `bytes` or `decimal`. A failure refuses
the segment. A reference may only be a field, and an array only a field,
a record or tuple member, or the member of an optional or a `timed`. A
`max_array` may only be a box field
or a stream's item, the value or an argument of an `attr` field, or the
member of a record, tuple or `timed` reached from one of these through
records, tuples and `timed` values alone; a `max_array` under any other kind is refused. A `timed` may go wherever a record may.
An `attr` may only be a box field, never a stream's item or a member, and
its `T` and arguments may not be or hold a `timed`, an `attr` or a
reference. A reader recomputes every offset and the size from the encoding
above and refuses a description that differs, and refuses with
`status::corrupt`:

- a flag other than the two above, bit 0 included;
- settable without a request part, or settable with anything but one
  argument whose type is `T`;
- settable when `T` is absent;
- arguments without a request part;
- an `attr` with neither a `T` nor a request part, or whose head count is
  not the argument count plus 0 or 1;
- a nonzero byte among the 6 after the argument count.

A nonzero flags byte on any other kind is refused too.

### Decoding checks

A stable sequence number shows a copy is consistent, not that it holds a
value Python can have. Readers check presence bytes and `bool` (0 or 1),
reserved flag bits (0), union tags and enum and literal positions (below
their count), lengths (at most the capacity), date ordinals (1 to
3652059), times (below a day), offsets (within 1439 minutes either way)
and timedeltas (within Python's range), and treat a failure as a corrupt
value.

A `bool` is 0 or 1 wherever it is stored, as a field (kind 0) or inside a
described kind; any other byte is a corrupt value.

### Writing a max_array box field

The bytes written for a `max_array` box field are its shape line and the
elements that line counts, no more, so a box write of a small array
copies only that array. A writer that sends any other length, or a line
with a dimension above its maximum, gets `status::range` and the field
keeps its value. A `max_array` inside a record, a tuple or a `timed` is
written with the whole value around it, at the size of its maximum.

### The timestamp of a timed value

A writer that wants the time of the write in a `timed` value stores the mark
`-2**63` as its timestamp. A box write replaces every mark in the values it
stores with the system clock in nanoseconds since the Unix epoch, read once
after the write takes the lock, so all the marks of one write get one time
and, unless the system clock is set back, the stamps follow the order of the
writes. Create stamps the initial
values the same way before it stores the magic, and a stream sender stamps
an item before it publishes its slot. A C or C++ writer may store the mark
or a time of its own. Since the mark is replaced, a timestamp of `-2**63`
cannot be stored, and no reader finds one in a value it reads.

### The request protocol

An `attr` field with a request part carries requests from any process to the
one process that serves the field, and carries the answers back. Each step
that changes the field runs under the box's write lock, as a write does (see
Sequence lock), so it moves the generation and the field's write count and
wakes the waiters, and every existing wait notices it. A step that finds
nothing to change gives the lock back with `seq` and the write count as they
were and wakes nobody, because otherwise an idle server and the process
watching it would wake each other forever. The steps, with the `handle`
function of each:

1. Send (`request_send`) adds 1 to `sent`, stores the arguments and returns
   `sent` as the request's number. Numbers start at 1, and no two callers
   get the same one.
2. Take (`request_take`) returns 0 when `taken` equals `sent`, since no
   request is waiting. Otherwise it copies the arguments, sets `taken` to
   `sent` and returns that number, which leaves every request below it that
   was never taken superseded.
3. Answer (`request_answer`) runs after the server's handler, which runs
   without the lock. It writes the answer to request `taken` into entry
   `answered % 4` and adds 1 to `answered`: status 1 with the result, or
   status 2 with an error text of at most 256 bytes. An answer to any other
   request, or to one already answered, writes nothing and gives
   `status::ended`, so a handler that finishes after its server left
   changes nothing.
4. Claim (`serve_claim`) records the serving process's `start`, `pidns` and
   `pid` (see Liveness). While the recorded process runs, a claim gives
   `status::busy`, including a second claim by that same process. When the
   recorded process has exited, the claim replaces it and first writes the
   failed answer "the server exited" to the request it took and never
   answered.
5. Release (`serve_release`) clears the identity when it names the releasing
   process, and writes the failed answer "the server stopped" to a request
   that process took and never answered. A release by any other process
   changes nothing.

A caller learns what became of its request `n` through `request_answer_of`,
which reads without the lock: it copies the request line, the identity and
the four entries and retries on `seq`, as a read does. It then decides in
this order:

- an entry numbered `n` holds the answer, or its error text;
- `n` of 0 or above `sent` is `status::range`;
- `n` above `taken` and below `sent` is superseded: a later send replaced
  it and no server took it, so none ever will;
- any other `n` at or above `taken` is still pending, or, when the caller
  asks for the server check, `server_exited` once a recorded server's
  process has ended;
- when all four entries hold numbers above `n`, four later answers
  overwrote its answer;
- otherwise a later request superseded it before the server took it.

The answers form a ring of four because a single entry would let a fast
handler overwrite an answer before a caller woken late had read it. The
ring is indexed by `answered` rather than by request number, so the entries
stay in the order they were written and an answer is overwritten only by
four later ones, which only a caller that stalls through four whole handler
runs sees.

### Writing a list, set or dict

The bytes written for a list, set or dict field are its length and the
slots it uses, shorter than the field when it is not full; a reader copies
the same part.

A writer fills each slot of a set or dict with zero bytes before it
encodes the element or item there, so the bytes after a `str`'s length,
under an absent optional and in padding are zero. A reader that finds an
element or key by comparing slot bytes, as `BoundedSet` and `BoundedDict`
do, relies on this and does not clear them, so an element or key another
writer stores with nonzero bytes there is not found.

The slots of a set or dict hold its elements or items in no specified
order. Python writes a dict in insertion order and a set in whatever
order it holds its elements, and a reader keeps the order it finds. A
reader that finds the same set element or dict key in two slots keeps the
first slot, and for a dict the later slot's value replaces the first
one's.

## Schema identity

The schema is the list of fields that fixes a record's shape: names, kinds,
capacities and their order. The schema hash shows that a creator and an
attacher agree on it and on the class's meaning.

- Hash text: the identity, then one `name:kind:capacity` per field in
  declaration order (base class fields first), joined with `|`, encoded as
  UTF-8. Kinds are the words `bool`, `int`, `float`, `str`, `bytes`;
  capacity is the payload size in bytes (8 for `int` and `float`, 1 for
  `bool`). A `ref` field enters as `name:ref:<identity>`, or
  `name:ref?:<identity>` when it may be empty (annotated `X | None`), with
  the identity of the class it refers to in place of the capacity.
- A field of a kind from 6 on enters as `name:<type text>`. The type text
  of each kind, with `T` for the type text of a member:
    - `complex`, `date`, `time`, `datetime`, `timedelta`, `uuid` and the
      kinds 13 to 23 (`int8` to `datetime64`): the kind name alone.
      `bool:1`, `int:8` and `float:8` are the texts of those kinds inside a
      described type.
    - `numpy.int64`, `numpy.float64`, `numpy.complex128` and `numpy.bool_`
      have the bytes of kinds 1, 2, 6 and 0, so they enter as `int:8`,
      `float:8`, `complex` and `bool:1`, as the Python types do.
    - `str:n`, `bytes:n` and `decimal:n`: `n` is the capacity in bytes.
      A `bytearray` is `bytes:n`.
    - `enum(A,B)`: the member names in definition order.
      `flag(R=1,W=2)`: each member name with its value.
    - `literal(v,...)`: each value in order as `None`, `True` or `False`,
      `int:1`, `str:'x'` (the Python `repr`), `bytes:b'x'` or
      `member:NAME` for an enum member.
    - `optional(T)`, and `union(T,...)` with the members in the order
      stored.
    - `record(name:T,...)` for a dataclass, `NamedTuple`, `TypedDict`,
      attrs class or `msgspec.Struct`, with the members in order. A
      `TypedDict` key that may be missing enters as `name?:optional(T)`.
    - `tuple(T,...)` for a fixed-length tuple.
    - `list[n](T)`, `set[n](T)` and `dict[n](K,V)`: `n` is the capacity in
      elements. A `frozenset` is a `set`; `tuple[T, ...]` is a `list`.
    - `array(dtype,d1xd2x...)`, as in `array(float32,2x3)`.
    - `max_array(dtype,d1xd2x...)` with the maximum dimensions, as in
      `max_array(uint16,2048x2048)`.
    - `attr(F;T;A,...)` with `F` the names `timed`, `settable` and
      `request` in that order, joined by `,`: `timed` when `T` is a type,
      `settable` and `request` as the flags say. `T` is the value's text or
      `none`, and `A,...` the argument texts in order, as in
      `attr(timed,request;float:8;int:8)`.

- `schema_hash`: the first 8 bytes of SHA-256 over that text, read as a
  little-endian `u64`.
- A stream's `schema_hash` is taken the same way over `stream|` followed by
  the item's type text, with `bool:1`, `int:8` and `float:8` for those
  kinds: `stream|float:8` for an item of `float`, whose hash is
  `0xca61a9c40c375b90`.
- Identity: the `identity=` class keyword, a non-empty string without `|`,
  the character that separates the parts of the schema text; without it,
  `module.qualname`. A subclass does not inherit its base's identity.
- The default box name is 16 hex digits of SHA-256 over the identity, so a
  class that sets `identity=` is found by that identity from any package or
  language, with no explicit name.
- A set identity lets another language agree with Python on a string both
  sides write down, rather than on a Python module path. Moving or renaming
  the Python class then keeps the hash, two packages can each declare a
  matching class and share a box, and changing the identity (`"mailbox/2"`)
  refuses processes of the old meaning when no field changed (a change of
  units, for instance).
- `sharedbox.hpp` does not carry SHA-256; C and C++ callers compute the
  hash with their own library.
- Test vector:

  ```text
  __main__.Mailbox|letters:int:8|flag_up:bool:1|owner:str:32
  schema_hash  = 0x8538759c8a4421cd
  default name = e0c7ece8401e643a    (16 hex digits of SHA-256 over "__main__.Mailbox")

  __main__.Carrier|label:str:4|stop:ref:mailbox/1
  schema_hash  = 0xd7d5cb9582628433

  __main__.Carrier|label:str:4|stop:ref?:mailbox/1
  schema_hash  = 0xbc2d9647a100ee6b

  demo/1|when:date|mode:enum(RED,BLUE)|tags:list[2](str:4)|note:optional(int:8)
  schema_hash  = 0x2a9e5c5cc2876a4c

  scale/1|grams:uint16|reading:float32|raw:int:8|left_at:datetime64|parts:list[4](int8)
  schema_hash  = 0x3c1107337e5bf226
  ```

  The `demo/1` line is a class with `identity="demo/1"` and the fields
  `when: date`, `mode: Color` (members `RED` and `BLUE`),
  `tags: Annotated[list[Annotated[str, Capacity(4)]], Capacity(2)]` and
  `note: int | None`. The `scale/1` line is a class with
  `identity="scale/1"` and the fields `grams: np.uint16`,
  `reading: np.float32`, `raw: np.int64`, `left_at: np.datetime64` and
  `parts: Annotated[list[np.int8], Capacity(4)]`.

## Stream layout

A stream is a ring of `capacity` slots, at least 2, that one sender writes
and up to `max_readers` readers (1 to 4095) copy out of. Its common line
holds the magic `SBX_STRM` (`0x4D5254535F584253`), the
[format version](#versioning-rules), and a `waiter_slots` of
`max_readers + 1`, one slot for each reader and one for the sender. Every
size and offset is 64-bit, so a ring may pass 4 GiB; the slots end at or
below 2^46 bytes. The mapping holds, from offset 0:

```text
offset 0     common line       64 bytes (every kind)
offset 64    line 1            written once at creation
offset 128   line 2            the sender's words
offset 192   line 3            the readers' words
offset 256   reader table      max_readers x 64 bytes
             waiter slots      (max_readers + 1) x 32 bytes
             (zero padding up to a multiple of 64)
slots        slots             capacity x slot_size bytes
types        description table types_size bytes
             (zero padding up to a multiple of 64)
metadata     metadata area     metadata_size bytes; only when metadata is not 0
             (zero padding up to a multiple of 4096)
```

```cpp
struct stream_header {              // sharedbox::stream_header, 256 bytes
    common_header common;           //   0
    // line 1: written once at creation
    uint64_t capacity;              //  64  slots in the ring, at least 2
    uint64_t slot_size;             //  72  bytes per slot, a multiple of 64
    stored_field item;              //  80  the item's entry, at offset 0
    uint8_t  reserved1[8];          //  96  zero
    uint32_t types_size;            // 104  bytes of the description table
    uint32_t reserved2;             // 108  zero
    uint32_t max_readers;           // 112  1 to 4095
    uint32_t metadata_size;         // 116  bytes of the metadata area, 0 for none
    uint64_t metadata;              // 120  offset of the metadata area, 0 for none
    // line 2: the sender's words
    uint64_t write_pos;             // 128  items sent; the next send's position
    uint64_t sender_start;          // 136  the sender's start time, see Liveness
    uint64_t sender_pidns;          // 144  the sender's pid namespace; 0 on Windows
    uint64_t sender;                // 152  pid << 32 | gen << 8 | state, see Waiter slots
    uint32_t data_word;             // 160  readers sleep on it (Linux)
    uint32_t readers_epoch;         // 164  changed when a reader joins, leaves or is freed
    uint32_t space_waiting;         // 168  sender threads asleep on space_word
    uint8_t  reserved3a[4];         // 172  zero
    uint64_t release_floor;         // 176  lossless readers below it do not block
    uint64_t metadata_head;         // 184  the newest metadata version, 0 for none
    // line 3: the readers' words
    uint32_t space_word;            // 192  the sender sleeps on it (Linux)
    uint32_t lossless_readers;      // 196  open lossless readers
    uint32_t data_waiting;          // 200  reader threads asleep on data_word
    uint8_t  reserved4[52];         // 204  zero
};

struct reader_entry {               // sharedbox::reader_entry, 64 bytes
    uint64_t position;              //  0  the next position this reader reads
    uint64_t owner;                 //  8  pid << 32 | gen << 8 | state, see Waiter slots
    uint64_t start;                 // 16  the owner's start time, see Liveness
    uint64_t pidns;                 // 24  the owner's pid namespace; 0 on Windows
    uint32_t mode;                  // 32  gen << 8 | mode (1 lossless, 2 lossy, 3 latest); 0 before a position
    uint8_t  reserved[28];          // 36  zero
};
```

- The waiter slots are the core's; see Waiter slots. A waiter slot's index
  is not tied to a reader entry's index.
- A reader entry's `owner`, `start` and `pidns` follow the rules of a
  waiter slot's, with the same owner word, states, generations and
  stamps. Its `mode` is its guard word, `gen << 8 | mode`, where `gen` is
  the generation of the reader's claim and the low 8 bits hold the mode.
- The sender's `sender`, `sender_start` and `sender_pidns` are an owner
  word and its stamps too. The sender has no guard word, and its word has
  a fifth state, ended (4), which nothing changes: the stream has ended
  once the word is ended. A new stream's word is 0, free with generation
  0, and the sender's word is never free again after its first claim.
- `release_floor` is a position, 0 until a sender first releases a reader.
  Only the sender stores it, and it only grows. A lossless reader whose
  `position` is below it does not hold the sender back; see Send and receive.
- The reader table, the slots and the description table are not stored in
  the header: their offsets follow from `capacity`, `slot_size`,
  `max_readers` and `types_size`.
- Slot `i` starts at `slots + i * slot_size`. It holds an 8-byte `seq` at
  its start and the item at `max(8, item alignment)`, so an item aligned to
  64 bytes (an array, or a record holding one) starts 64 bytes in.
  `slot_size` is the end of the item rounded up to a multiple of 64.
- The item is the bytes of one value in the encodings above, a length prefix
  included, described by `item`, an entry as the field table holds, whose
  offset is 0, and the description table. An item of a kind this build does
  not know, or holding one at any depth, is opaque bytes (Versioning
  rules): readers receive it, and `sender()` refuses it with
  `status::range`.
- The item's `seq` for position `p` is `2p + 1` while the sender writes it
  and `2p + 2` once it is published. 0 means the slot was never written.
  Position `p` lives in slot `p % capacity`.
- Open copies lines 0 and 1, checks only that copy and uses it; lines 2
  and 3 change while the stream is open. It checks the common line as for
  every kind. It then computes the offsets of the fixed parts from the
  shape: the reader table at 256, the waiter slots right after it, the
  slots at the next multiple of 64, and the description table right after
  the slots. Without a metadata area, `metadata` and `metadata_size` are 0
  and the mapping is at least the description table's end rounded up to
  4 KiB. With one, `metadata` is a multiple of 64 at or after the
  description table's end, `metadata_size` is at least 64, and the mapping
  is at least the area's end rounded up to 4 KiB; the area is then checked
  as Metadata describes. A larger mapping is accepted, so a later minor
  version can add after the area. `capacity` must be at least 2,
  `max_readers` 1 to 4095, `waiter_slots` `max_readers + 1`, `slot_size` a multiple of 64, and
  `types_size` a multiple of 8 and at most 16 MiB. A failed check is
  `status::corrupt`. Last, open parses the item type and requires that
  `slot_size` is what the item needs. An item of a kind open does not
  know, or holding one, opens as opaque bytes.

## Metadata

A box or a stream may have a metadata area, which holds numbered versions
of one document each. Three header fields describe it:

| field | box | stream | written |
| --- | --- | --- | --- |
| `metadata_size` (`u32`), the area's size in bytes | offset 108 | offset 116 | once, at creation |
| `metadata` (`u64`), the area's offset, 0 for none | offset 112 | offset 120 | once, at creation |
| `metadata_head` (`u64`), the newest version, 0 for none | offset 120 | offset 184 | by each add |

The area starts at the first multiple of 64 after the last part of the
segment, which is the record for a box and the description table for a
stream, and the mapping grows to cover it. A segment created without a
metadata area has `metadata` 0, `metadata_size` 0 and `metadata_head` 0.
The area holds, from `metadata`:

```text
offset 0     first line        64 bytes, written once at creation
offset 64    version entries   entries x 32 bytes
             ring              ring_size bytes, holding the documents
```

```cpp
struct metadata_line {              // sharedbox::detail::metadata_line, 64 bytes
    uint32_t entries;               //  0  version entries, 2 to 65535
    uint32_t reserved0;             //  4  zero
    uint64_t ring_size;             //  8  bytes of the ring, a multiple of 8, at least 24
    uint64_t reserved1[6];          // 16  zero
};

struct metadata_entry {             // sharedbox::detail::metadata_entry, 32 bytes
    uint64_t seq;                   //  0  odd while written, 2v + 2 once it holds version v, 0 once reclaimed
    uint64_t version;               //  8  the version it holds
    uint64_t position;              // 16  where the version takes effect
    uint32_t offset;                // 24  start of the document in the ring
    uint32_t length;                // 28  bytes of the document
};
```

- `64 + entries * 32 + ring_size` is at most `metadata_size` and at most
  2^32 - 1, so every ring offset fits a `u32`.
- Versions count from 1, and version `v` lives in entry `v % entries`.
- A document starts at a multiple of 8 and is stored whole: right after the
  end of the newest version's document, rounded up to a multiple of 8, or
  at 0 when it would pass the end of the ring there. A document is at most
  a third of `ring_size`, rounded down to a multiple of 8, so a new
  document never overwrites the newest one, and with at least two entries
  the newest version's entry is never reused either.
- A version's `position` is where it takes effect. On a stream it is
  `write_pos` when the version was added, so the version applies from the
  next item sent; version 1 given at creation has position 0. On a box it
  is the generation (`seq >> 1`) that the write adding it leaves; version 1
  given at creation has generation 0.
- The Python side sizes the ring as `metadata_capacity` rounded up to a
  multiple of 8 (65536 when `metadata` is given and `metadata_capacity` is
  not), with `metadata_versions` entries, 64 by default.
- Open copies the area's first line, checks the copy and uses only the
  copy: `entries` 2 to 65535, `ring_size` at least 24 and a multiple of 8,
  and the sizes above. A failed check is `status::corrupt`. An entry's
  `offset` and `length` change with each add, so a read checks them (see
  Add and read metadata).

### Documents

A document is one value encoded as CBOR (RFC 8949), restricted to a subset
that maps one to one onto the values the Python side accepts:

| Python | CBOR |
| --- | --- |
| `None` | simple value null (major type 7, 22) |
| `bool` | false and true (7, 20 and 21) |
| `int` from -2^64 to 2^64 - 1 | major types 0 and 1 |
| `float` | half, single or double float (7, 25 to 27), NaN and infinities included |
| `str` | text string (major type 3), valid UTF-8 |
| `bytes` | byte string (major type 2) |
| `list` or `tuple` | array (major type 4) |
| mapping with `str` keys | map (major type 5) whose keys are text strings, each key once |

Every length is definite, and nothing follows the value. Tags (major type
6), undefined, the other simple values, and nesting deeper than 32 arrays
and maps are outside the subset. `sharedbox::metadata_ok` checks that a
document is well formed and inside the subset, not that it is canonical,
so a C or C++ producer brings its own encoder. The Python side encodes
canonically, so equal values give equal bytes, and decodes a map as a
`frozendict` and an array as a tuple.

## Versioning rules

A segment carries one version in its common line, the format version,
whatever its kind: `layout_major` at offset 8 and `layout_minor` at offset
10, each a `u16`. This page describes format 2.0, so bytes 8 to 11 are
`02 00 00 00`. The magic still names the kind.

- A reader refuses a `layout_major` it does not know with `status::layout`:
  this version opens major 2. A segment of `sharedbox` 0.12 or earlier holds
  its core major, 1, at offset 8 and is refused the same way, and a reader
  of 0.12 refuses a format 2 segment because it takes the 2 for a core major
  it does not know.
- A reader opens a segment whose `layout_minor` is higher than its own, and
  ignores what it does not know. A handle reports the lower of the
  segment's minor and its own.
- A minor version may only add: fields in bytes that are reserved and zero
  in older minors, or features that stay off unless the segment says they
  are on and the reader knows them.
- That includes kinds: `handle::open` and `handle::from_capsule` accept a
  field, and `stream::open` and `stream::from_capsule` an item, whose kind
  code they do not know or that holds a member of such a kind at any
  depth. The value is the opaque bytes of its entry's span, and its
  description, if it has one, is never read. The span must have a size of
  at least 1 byte and an alignment of at most 64, the offset must be a
  multiple of the alignment, and the value must lie inside its parent, the
  record or the enclosing value, without overlapping its siblings. A
  member's parent checks it as it checks a known member: a record's or
  tuple's lies inside the record and apart from the others, and an
  optional's, a union's, a list's or a dict's sits where the encoding puts
  a member of that size and alignment.
- A reader opens and reads a field or a stream's item of a kind it does
  not know, or one holding such a member, and `type_view::holds_unknown`
  reports both. `write`, `write_held`, the steps of an `attr` and the set
  and dict helpers of `bounded.hpp` return `status::range` for such a
  field, `sbx_write` returns `SBX_E_RANGE`, and `stream::sender` returns
  `status::range` for such an item, so none of them converts a value of an
  unknown kind. `handle::held_bytes` gives raw access to the bytes of any
  field while a record write is held, an opaque one included, and leaves
  what goes into them to the caller. `handle::create`,
  `handle::create_unpublished` and `stream::create` refuse a description
  table that holds such a kind at any depth, also with `status::range`. No
  call gives `status::unsupported`, because such a value opens as opaque
  bytes. The Python extension, which converts every value, refuses such a
  box or stream with `SchemaMismatchError`, naming the kind.
- A change to how existing bytes are read or written raises the major.
- The package takes a semver major step whenever the major changes; before
  1.0, a minor version step does.

## Protocols

Every shared word is a plain integer in the mapping, accessed through
`std::atomic_ref` with the orderings given here.

### Create

Before the first step, create checks the field specs and the description
table. A table that holds a kind this library does not know, at any depth,
is refused with `status::range` (see
[Versioning rules](#versioning-rules)).

1. Create the mapping (see Names) at its full size, rounded up to 4096.
   On Linux the size is reserved with `posix_fallocate`, retried on
   `EINTR`, so a `/dev/shm` too small for the box fails here with an OS
   error instead of a later `SIGBUS`; `ftruncate` is the fallback where
   the file system does not support it. New pages read as zero on both
   platforms.
2. Write the field table, the creator fields and the rest of the common
   line except `magic`, then the box line's geometry. `layout_major` and
   `layout_minor` are the format version of this library.
   `create_id` comes from the OS random source (`getrandom` on Linux,
   falling back to `/dev/urandom` where it is missing or refused;
   `BCryptGenRandom` on Windows) and is drawn again if 0. The creator
   fields are this process's pid, start time and pid namespace. Every
   waiter slot is free because the pages are zero.
3. Write the initial field values into the record. If the box has a
   metadata area, write its first line and zero entries and, with an
   initial document, add it as version 1 at generation 0 without taking
   the lock (see Add and read metadata).
4. Store `magic` (`SBX_BOX_`) with release ordering. Until then no attach
   succeeds.
   `handle::create` does this at once. `handle::create_unpublished`
   stops before it, so the creator can write through its handle first
   (the Python layer runs `__post_init__` there), and
   `handle::publish()` stores `magic` later, with a compare-exchange
   from 0; it returns `status::range` when `magic` is already stored,
   which is always the case for a handle made by `open` or
   `from_capsule`.
5. On a failure after step 1, remove the name (Linux) and close.

### Attach

1. Open the mapping by name and map all of it. Linux: `fstat` gives the
   size, and a mapping smaller than one page is waited for, since its
   creator sizes it right after making the name. Windows: `VirtualQuery`
   on the view gives the size.
2. Wait for `magic` with acquire ordering, with backoff (spin, yield, then
   sleeps doubling up to 1 ms), up to the timeout. A mapping that never
   gets `magic` is `status::not_found`.
3. Copy the common line and bytes 88 to 119 of the box line, leaving out
   the words that writes, waits and metadata adds change, and check only
   the copy.
   Checks run in this order, and the first to fail decides the status:
    1. The magic is one this library knows, else `status::foreign`: the
       segment was made by another version of `sharedbox` or is not a
       `sharedbox` segment.
    2. The magic is the one of a box, else `status::kind_mismatch`: the
       name holds a segment of another kind.
    3. `layout_major` is the major of the
       [format version](#versioning-rules), else `status::layout`.
    4. `size` equals the mapping size and `waiter_slots` is in 1 to 4096,
       else `status::corrupt`.
    5. Every geometry field against the mapping size, before reading
       through it: the mapping is at most 2^32 - 4096 bytes, `field_count` is in range,
       the record is 64-byte aligned, after the waiter
       slots and inside the mapping, with `record + record_size` at most
       2^32 - 4096, then the metadata area: `metadata` and
       `metadata_size` both 0, or `metadata` a multiple of 64 at or after
       the record's end, with `metadata_size` at least 64 and the area
       inside the mapping, then each field table entry (its span and
       `extra` as Descriptions checks every entry, the field inside the
       record, aligned, no two fields overlapping), then the description
       table (Descriptions). A value of an unknown kind, a field or a
       member at any depth, is opaque (see
       [Versioning rules](#versioning-rules)). A failed check is
       `status::corrupt`.
   For `foreign` and `kind_mismatch`, the error's `found` holds the magic
   that was read. For `layout` it holds the version:
   `layout_major << 16 | layout_minor`.
4. Copy the field table and use only the copy afterwards. If `metadata`
   is not 0, copy the metadata area's first line, check it (see Metadata)
   and use only that copy too.
5. Free the waiter slots of dead processes (see Waiter slots).

`handle::open` does not compare schema hashes: the caller compares
`schema_hash()` with its own.

### Sequence lock

- Read: load `seq` with acquire; if odd, back off and retry; copy the
  field and load its write count; an acquire fence; load `seq` again and
  retry if it moved. The count is read inside the same window, so a value
  and its version always match.
- Write: compare-and-swap `seq` from even `s` to `s + 1` (acquire), then a
  release fence; store `writer_pid`; write the values; increment each
  written field's count; unlock; wake.
- Unlock: if `seq` still equals `s + 1`, clear `writer_pid`; then
  compare-and-swap `seq` from `s + 1` to `s + 2` (release), and do nothing
  if the swap fails. A failed swap means a `force_unlock()` released this
  writer's lock while it was still running, and `seq` may now belong to a
  later writer's lock. A plain store of `s + 2` would release that later
  writer's lock and move `seq` backwards. The check and the clear are two
  operations, so a `force_unlock()` and a new writer's lock that both land
  between them leave the new writer's `writer_pid` at 0; the lock is not
  affected, and only a later `LockTimeoutError` names pid 0 instead of
  the holder.
- Record write (`begin_record_write`): the write's lock, held across any
  number of stores; each field it changed has its count incremented once,
  then unlock and wake. An aborted record write gives the lock back without
  counting and wakes nobody. `seq` still becomes `s + 2`, so the generation
  moves by one and a reader that copied bytes during the write retries;
  watchers compare write counts, so they report nothing.
- Generation: there is no separate counter. Every write adds exactly 2 to
  `seq`, so the generation is `seq >> 1` (`generation()` returns it). A
  `force_unlock()` that stores `seq + 1` counts as one generation, since
  the dead writer may have changed data.
- A reader or writer gives up after the lock timeout with
  `status::lock_timeout`.
- `force_unlock()`: if `seq` is odd, compare-and-swap it to `seq + 1`;
  `writer_pid` stays as it was, as a record of who held the lock.

### Waiter slots

- `waiter_slots` is set at creation: the `max_waiters` class keyword,
  default 64, 1 to 4096.
- Owner word: a slot's `owner` is `pid << 32 | gen << 8 | state`. The
  state is free (0), claiming (1), owned (2) or freeing (3); ended (4) is
  for a stream's sender only. `gen` counts the slot's claims in 24 bits,
  from 1, and goes from 16,777,215 back to 1, skipping 0. A free slot keeps
  the generation of its last owner, and a new segment's slots are all
  zero: free, generation 0. `start` and `pidns` are the owner's stamps.
  `start` is 0 until an owner stamps it and again after a free. A free
  never writes `pidns`, so it keeps the previous owner's value until the
  next claimer stores its own, and is 0 only on a slot never claimed.
- Guard word: while a wait runs in the slot, `asleep_on` holds
  `gen << 8 | index`, the generation of the owner's claim and the index of
  the sleeper count the wait added 1 to. A box has one, `sleepers`, at
  index 0; a stream has `data_waiting` at index 0 and `space_waiting` at
  index 1. Since no generation is 0, `asleep_on` is 0 only when no wait
  runs.
- Register: first finish every free that stalled and free every slot
  whose owner is dead (Liveness). Then claim a slot in three steps:
  1. change `owner` from `free(g)` to `claiming(pid, g + 1)` with a
     compare-and-swap;
  2. clear `interrupt`, store `pidns`, then `start` (release);
  3. change `owner` from `claiming(pid, g + 1)` to `owned(pid, g + 1)`
     with a compare-and-swap.

  If step 3 fails, another process judged the claimer dead and freed the
  slot in between, and the claimer claims again. No free slot gives
  `status::no_slot`.
- A scan reads `owner`, then the stamps, then `owner` again, and skips the
  slot if the word changed. The generation makes this exact: two claims by
  the same pid differ in it. An owned slot's owner is judged by its pid
  and stamps, a claiming slot's by the stamps written so far. A claiming
  slot's `start` never belongs to a previous owner, but until the claimer
  stores its own `pidns` the slot holds the previous owner's.
  [Liveness](#liveness) decides from these values whether the owner has
  exited.
- Free: a compare-and-swap changes `owner` from `owned(pid, g)`, or from a
  dead `claiming(pid, g)`, to `freeing(pid, g)`. The freer then reads the
  stamps, checks that `owner` still holds `freeing(pid, g)`, and runs
  three steps. Each is a compare-and-swap keyed on `g` or on a value read
  under the freeing word, so a step that runs twice changes nothing the
  second time:
  1. change `asleep_on` from a guard word of generation `g` to 0, and only
     if that succeeds subtract 1 from the count its index names. An index
     that names no count this kind keeps is cleared without a
     subtraction, so a corrupt slot cannot make the freer write elsewhere;
  2. if the `start` read is not 0, change `start` from that value to 0.
     A free never writes `pidns`: every process of one namespace stores
     the same value, so no compare-and-swap of it can tell a late freer
     from a new claimer's store. The next claimer overwrites it before it
     stores `start`;
  3. change `owner` from `freeing(pid, g)` to `free(g)`.
- Any process that finds a slot in freeing runs the same steps, whether the
  freer before it died, stalled or still runs, so a free that stopped part
  way always finishes. A freer that runs late, after the slot went free and
  was claimed again, changes nothing: the owner word and the guard word
  carry the new generation, and the new owner's `start` differs from the
  value the freer read.
- Release: the owner's own release takes the same path from its own
  `owned` word. A handle frees only a slot it claimed that is owned under
  its own `(pid, start, pidns)`; a child created by `fork` inherits its
  parent's claims but leaves them to the parent.
- A thread waits in a slot it holds, one thread at a time, and a slot is
  not released while a wait in it runs. The Python watcher registers one slot
  for its lifetime, and a one-off `Segment.wait()` without a slot claims
  one for the call.
- The slot table and the protocol above are the core's, shared by every
  kind; a stream sizes its table at `max_readers + 1`. No count of claimed
  slots is stored: a program that needs one reads the owner words.

Known limits:

- An owner killed between adding 1 to a sleeper count and storing its
  guard word, or an owner or freer killed between taking a guard word back
  and subtracting, leaves that count one too high. Whoever resumes such a
  free finds the guard word already 0 and skips the subtraction, so the
  count is never too low.
- On Linux, a claimer killed before it stores `pidns` is judged on the
  `pidns` the slot kept, the previous owner's or 0 on a slot never
  claimed. When [Liveness](#liveness) counts that value as alive, the
  slot stays claimed for good.
- A live claimer judged dead, as when it sits in another pid namespace
  than the `pidns` its slot kept from the previous owner, has its slot
  freed and claimed again, and its late stamp stores can overwrite the new
  owner's stamps.
- A stalled freer acts on a new owner only if the slot's generation wraps,
  16,777,215 claims, while it is stalled.
- A free clears only the `start` stamp, and only when the freed owner had
  stamped it. A late freer therefore clears a new owner's `start` only if
  that owner started in the same clock tick as the dead one, so that the
  value the freer compares against matches. The owner then no longer finds
  the slot its own: its waits in the slot give `status::range`, and in
  Python a one-off `wait()` raises and the watcher moves to another slot.
  It cannot release the slot either. From then on a process in the pid
  namespace the slot records judges the owner by its pid alone and frees
  the slot once no process has that pid; a process in another namespace
  counts the owner as alive.

A count that is too high costs a system call on each write; it never loses
a wake-up.

### Wait and wake

- Wait (slot `i`, last seen generation `g`, timeout):
  - Add 1 to `sleepers`, then store the guard word `gen << 8 | 0` in slot
    `i`'s `asleep_on`, `gen` being the generation of the slot's owner word,
    both sequentially consistent, for the whole wait. Then
    load `wake_word` (sequentially consistent), then return at once if
    `seq >> 1 != g` or slot `i`'s `interrupt` is set (clearing it with a
    compare-and-swap).
  - On every return, change `asleep_on` from that guard word to 0 with a
    compare-and-swap, and subtract 1 from `sleepers` only if it succeeds.
    The order keeps the count from going below the number of threads inside
    a wait: a freer of the slot takes the 1 back only after the store, and
    only once.
  - Linux: `FUTEX_WAIT` (shared, not private) on `wake_word` with the value
    loaded before the check, so a write in between makes the call return
    at once.
  - Windows: wait on event `i`, which the waiter's process opens on first
    use and keeps.
  - Check again after waking; a wake may be spurious. Past the timeout the
    result is `status::timeout`.
- Wake, after every write:
  - The swap that unlocks `seq` is sequentially consistent. Then load
    `sleepers` (sequentially consistent). If it is 0, stop: no change to
    `wake_word` and no system call on the normal path. The load comes before
    the waiter's increment of `sleepers` in the single order of sequentially
    consistent operations, and the swap comes before the load, so the
    waiter's check of `seq` sees the new value.
  - Otherwise increment `wake_word` (sequentially consistent) before the
    wake. A Linux waiter whose load of `wake_word` came before the increment
    is refused sleep or woken. One whose load comes after it reads this
    increment or a later change, every change to `wake_word` being a
    read-modify-write, so the swap happens before its check of `seq`. On
    Windows the value of `wake_word` is not used, and the waiter's load stays.
  - Linux: one `FUTEX_WAKE` with `INT_MAX` waiters.
  - Windows: `SetEvent` on the event of every occupied slot.
- `interrupt(slot)`: set the slot's `interrupt`, then wake that slot. On
  Linux it increments `wake_word` and calls `FUTEX_WAKE`, and the other
  waiters check their own flag and sleep again; on Windows it sets that
  slot's event only. The flag stays set until the waiter sees it, so an
  interrupt sent before the wait starts still ends it.
- Each kind names the word a wait sleeps on: a box's `wake_word`; for a
  stream, `data_word` for readers and `space_word` for the sender. A wait
  returns when its kind's condition holds, the slot's `interrupt` flag is
  set, or the timeout passes. A box counts the threads inside a wait in
  `sleepers`, a stream the threads asleep on each word in `data_waiting`
  and `space_waiting`; a wake is made only when the count is not 0. Each
  wait stores its guard word in its slot's `asleep_on` as a box's wait
  does.
  On Windows a wake sets the event of every claimed slot, so the other end
  of a stream may wake and sleep again. `interrupt` on a stream end adds 1
  to that end's word and wakes it on Linux, and sets that slot's event on
  Windows.
- The Python watcher waits in steps of at most 1 s. Writes and `interrupt`
  wake it at once; after each step it checks that its slot still records
  its own `(pid, start, pidns)` and claims a new slot if not. While every
  slot is taken it checks for changes once a second instead of waiting.

### Liveness

A process is named by its pid and its start time.

- Start time: Windows, the creation time from `GetProcessTimes`; Linux,
  field 22 of `/proc/<pid>/stat`, parsed after the last `)`. A real value
  of 0 counts as 1.
- Dead: no process has the pid; or one does and its start time differs
  (the pid was reused); or, on Linux, its state is `Z` or `X`. On Windows
  a process whose handle is signalled has exited.
- Alive: the process exists but its start time cannot be read (another
  user, `/proc` mounted with `hidepid`, access denied on Windows), or the
  recorded start time was the unreadable marker. Nothing is freed on a
  guess, except a stream's sender with neither stamp (below).
- Pid namespaces (Linux): every recorded owner (a segment's creator, a
  waiter slot's owner, a stream's sender and readers, a request field's
  server) comes with its pid namespace, the inode number of
  `/proc/self/ns/pid`. When the inode number of
  `/proc/self/ns/time` is not that of the initial time namespace,
  `0xEFFFFFFA`, it goes in the upper 32 bits of the same value, because
  `/proc/<pid>/stat` shifts a start time by the reading process's time
  namespace. A kernel without time namespaces leaves the upper bits 0, and
  a `/proc/self/ns/time` that exists but cannot be read makes the whole
  value 0. An owner whose recorded namespace differs from the checking
  process's own counts as alive, because its pid cannot be checked from
  there, so only the owner itself, or creating the segment again, frees
  what it holds. This covers containers that share `/dev/shm` but not a
  pid namespace. A process that cannot read its own namespace records 0,
  which means unknown: an owner whose namespace is 0 counts as alive, and
  a checker whose own namespace is 0 counts every owner as alive. The one
  exception is a stream's sender: on Linux, a sender recorded with neither
  a namespace nor a start time counts as dead once its pid and both stamps
  stay unchanged for 100 ms (`claim_grace`), because a live claimer stamps
  within microseconds. A checker that cannot read its own namespace or
  start time does not apply this. See
  [Dead stream ends](#dead-stream-ends). Windows has no pid namespaces and
  records 0.
- The current pid is cached, and a `pthread_atfork` handler resets the
  cache in the child after `fork`; the start time and namespace are read
  on first use.

The Python extension uses the same rules for the creator fields: when a
create finds the name taken, `SegmentExistsError` says whether the creator
still runs, runs in another pid namespace, or has exited. For a box not
published yet it reads the creator fields without waiting for `magic`,
and a creator that still runs is reported as still creating the box.

### Send and receive

The sender writes position `p` into slot `p % capacity`, where `p` is
`write_pos`. Only the sender stores `write_pos`, and a process that ends or
replaces a dead sender, which completes its last publish (see Dead stream
ends).

Send:

1. Gate. With no lossless reader open (`lossless_readers` is 0) the sender
   skips this step. Otherwise it keeps the smallest `position` among the
   entries whose `mode` is lossless, and rescans the reader table when
   `readers_epoch` has changed or when `p` reaches that smallest position
   plus `capacity`. While `p` is at least the smallest position plus
   `capacity`, the ring is full for a lossless reader and the sender waits:
   with a timeout of 0 it gives `status::timeout` at once. Otherwise it
   rescans up to 1000 times (`spin_before_sleep`), then sleeps on
   `space_word` in steps of at most 0.1 s (`liveness_delay`), counting
   itself in `space_waiting` while it sleeps. `status::timeout` follows when
   the timeout passes. The scan leaves out every entry whose
   `position` is below `release_floor`.
   A send under `on_full::release` whose wait times out, a timeout of 0
   included, releases the readers that hold it back instead. It takes the
   candidate floor `p - capacity + 1`, since exactly the readers with
   `position + capacity <= p` hold position `p` back, and scans the table
   again with that floor. If the send can then go on, the sender stores
   `release_floor`, issues a release fence and goes on to step 2. The stored
   floor never goes down. A wait that ends in `status::interrupted` releases
   nothing.
2. Store `seq = 2p + 1`, then a release fence, copy the item, store
   `seq = 2p + 2` with release, and store `write_pos = p + 1` with release.
3. A sequentially consistent fence, then, if `data_waiting` is not 0, add 1
   to `data_word` and wake it.

A sender may reserve a slot (step 1 and the odd `seq` of step 2), fill it
for as long as it needs, and then either publish it (the rest of step 2,
then step 3) or give it up. The odd `seq` already ends the item
`p - capacity` that the slot held, so a lossy reader that has not taken it
misses it however the reservation ends. A slot given up keeps its odd
`seq`, which readers skip as they skip a send in progress, and `write_pos`
does not move, so the next send writes the same position again.

Receive, for a reader whose next position is `r`:

1. A lossless or lossy reader first loads the `seq` of slot `r % capacity`. If
   it is `2r + 2` the reader copies the item as in step 3 without reading
   `write_pos`, so it may take an item a moment before the sender stores
   `write_pos` for it, and its position may be `write_pos + 1` until the
   sender, or whoever ends or replaces a dead sender, stores `write_pos`.
   Otherwise it loads `write_pos` with acquire. If that is at most `r`
   there is nothing to read. The reader gives `status::ended` if the
   sender's word is ended (read before `write_pos`, since the word becomes
   ended after the last `write_pos`). Otherwise, with a timeout of 0 it
   gives `status::timeout` at once. With a longer timeout it checks
   `write_pos` up to 1000 times, then sleeps on `data_word` in steps of at
   most 0.1 s, counting itself in `data_waiting` while it sleeps.
2. A lossy reader with `write_pos - r > capacity` moves to
   `write_pos - (capacity - capacity / 2)`, with integer division: the
   middle of the ring, not its oldest item, whose slot the sender writes
   next. A latest reader with `write_pos - r > 1` moves to
   `write_pos - 1`. Both count the items they pass as missed.
3. Load `seq`, which must be `2r + 2`, copy the item, issue an acquire fence
   and load `seq` again. If it changed, the sender wrote a later position over
   the slot. A lossy or latest reader counts the item as missed and moves on. A
   lossless reader first issues an acquire fence and loads `release_floor` with
   acquire. The sender stored the floor before the release fence that comes
   before the odd `seq` the copy failed on, so the reader sees it. If `r` is
   below the floor the reader was released: it moves to
   `max(write_pos - 1, release_floor)`, counts the positions it passes as
   missed, stores the new `position` with release, adds 1 to `readers_epoch`,
   issues a sequentially consistent fence, wakes a waiting sender as in step 4
   and gives `status::released`. It then reads as if it had just joined at the
   newest item. A lossless reader that is not below the floor moves on without
   counting until it has received its first item; after that the gate rules
   this out, and it gets `status::corrupt`.
4. Store `position = r + 1` in its entry with release. A lossless reader
   then issues a sequentially consistent fence and, if `space_waiting` is
   not 0, adds 1 to `space_word` and wakes it.

A wait that ends with the slot's `interrupt` flag set gives
`status::interrupted` and clears the flag; the flag stays set until a wait
sees it, as for a box.

A reader joins in this order:

1. Free the entries and waiter slots of dead processes (see Dead stream
   ends), then claim a waiter slot. No slot free gives `status::no_slot`.
2. Claim a free entry in the three steps that claim a waiter slot: change
   `owner` from `free(g)` to `claiming(pid, g + 1)`, store `pidns`, then
   `start` (release), and change `owner` to `owned(pid, g + 1)`. Both
   changes of `owner` are compare-and-swaps. If the second one fails, the
   entry was freed in between, and the reader claims it again. No entry
   free gives the waiter slot back and `status::no_slot`.
3. Store the starting `position` with release: for `start_at::newest`
   `write_pos - 1`, or 0 before the first send, and for `start_at::oldest`
   `write_pos - capacity`, or 0. A lossless reader starts no lower than
   `release_floor`, loaded with acquire, since a reader below the floor would
   be released at its first receive.
4. If the reader is lossless, add 1 to `lossless_readers`. Then store its
   `mode`, `gen << 8 | mode` with the generation of its claim: while
   `owner` still holds `owned(pid, g + 1)`, change `mode` from the value
   read to that guard word with a compare-and-swap, and read `owner`
   again. If the entry left the claim before the store, the reader
   subtracts the 1 it added. If it left after, the reader takes the guard
   word back as step 1 of a free does and subtracts only if that
   succeeds. In both cases it claims again from step 2. Otherwise it adds
   1 to `readers_epoch` and issues a sequentially consistent fence. The
   count comes first so that a process killed in between leaves it too
   high, never too low.

A reader leaves only if its entry still holds `owned(pid, g)` with the
pid and generation of its own claim, so a child created by `fork` and a
reader whose entry was freed and claimed again leave the entry alone. It
frees the entry as Dead stream ends describes, starting from that word,
then adds 1 to `readers_epoch`. A lossless reader then adds 1 to
`space_word` and wakes it, since it may have been the one holding the
sender back. Last it gives back its waiter slot.

After claiming a waiter slot, the sender claims the sender's word, which it
reads as a scan reads a waiter slot's. From `free(g)` it claims the word in
the three steps that claim a waiter slot. An owned or claiming word gives
`status::busy` while its owner runs, and an owner that has exited is
replaced (see Dead stream ends). A word in freeing is an ending under way:
`sender()` finishes it and gives `status::ended`, as it does for an ended
word. Closing the sender takes the free path from its own `owned(pid, g)`
word, which ends the stream (see Dead stream ends), then gives back the
waiter slot; a sender whose word no longer holds that value leaves it
alone. Nothing changes an ended word, so no claim succeeds after a close. A
reader opened after the sender closed receives what is buffered, then
`status::ended`.

A process created by `fork` inherits its parent's senders and readers but
cannot use them: a send or receive from the child gives `status::range`, and
closing them in the child leaves the parent's entries alone.

### Dead stream ends

A wait never sleeps for more than 0.1 s (`liveness_delay`) at a time. After
each step that ends without a change, it checks the processes it waits for
with the rules of Liveness:

- A sender waiting for space frees the entries of readers whose process has
  exited, and `reader()` does the same before it claims anything. The scan
  reads each entry as a waiter slot is read and judges its owner by the
  same rules. A free begins with a compare-and-swap of `owner` from
  `owned(pid, g)`, or from a dead `claiming(pid, g)`, to `freeing(pid, g)`,
  and runs the three steps of a waiter slot's free, step 1 being the
  entry's own: change `mode` from a guard word of generation `g` to 0, and
  only if that succeeds and the mode was lossless subtract 1 from
  `lossless_readers`. Step 2 clears `start` and leaves `pidns`, and step 3
  changes `owner` to `free(g)`. A scan that finds an entry in freeing
  runs the same steps, so a free whose freer was killed part way still
  finishes. A freer that runs late changes nothing in an entry claimed
  again, because `mode` and `owner` carry the new generation. If the scan
  freed or finished any entry it adds 1 to `readers_epoch`, once. It then
  frees the waiter slots of dead processes.
- A reader waiting for data ends the stream when the sender's process has
  exited. It reads the sender's word as a scan reads a waiter slot's, and
  judges an owned or claiming word by the same rules. On Linux a claim
  with neither stamp, which those rules count as alive, counts as dead when
  the word and both stamps are unchanged 100 ms later (`claim_grace`),
  since a live claimer stamps within microseconds. A process that cannot
  read its own namespace or start time does not apply this. The reader
  changes the word from `owned(pid, g)`, or from a dead `claiming(pid, g)`,
  to `freeing(pid, g)` with a compare-and-swap and runs the three steps of
  a free:
  1. complete the dead sender's last publish (see below);
  2. if the `sender_start` read is not 0, change it from that value to 0,
     leaving `sender_pidns`;
  3. change the word from `freeing(pid, g)` to `ended`, with pid 0 and
     generation `g`.

  It then adds 1 to `data_word` and wakes it. Readers receive what was
  published, then `status::ended`. A reader or `sender()` that finds the
  word in freeing runs the same steps, so an ending whose process was
  killed part way still finishes, and a sender's close is the same free.
- `sender()` replaces a recorded sender whose process has exited, judged
  as above. It changes `sender_start` from the value it read to 0 with a
  compare-and-swap, so that no process judges its claim by the dead
  owner's start. It then changes the word from `owned(pid, g)` or
  `claiming(pid, g)` straight to `claiming(own pid, g + 1)` with a
  compare-and-swap, completes the dead sender's last publish, stores
  `sender_pidns` and then `sender_start` (release), and changes the word to
  `owned(own pid, g + 1)`. An ending and a replacement both begin with a
  compare-and-swap from the dead owner's word, so exactly one of them acts
  on it. If the last change fails, another process judged the claim dead
  before it was stamped. When that process was a reader, it began to end
  the stream, and `sender()` finishes the ending and gives
  `status::ended`. When it was another `sender()`, that call replaced the
  claim, and this one gives `status::busy` while the new sender runs.
- A sender killed after storing `seq` of slot `p % capacity` as `2p + 2` and
  before storing `write_pos` leaves `write_pos` at `p` with item `p` whole
  in its slot. Completing its last publish loads `write_pos` and, if that
  slot's `seq` is `2p + 2`, changes `write_pos` from `p` to `p + 1` with a
  compare-and-swap. If that succeeds it wakes `data_word` as a send does.
  Run twice, it changes nothing the second time. An ending runs it before
  the word becomes ended, and a replacement before it sends, so readers
  receive the item the dead sender published, then `status::ended` or the
  replacement's items.

Known limits:

- Only a wait notices a dead process. A sender that only sends with a
  timeout of 0 never frees a dead lossless reader, and a reader that only
  receives with a timeout of 0 never sees the stream end after its sender
  dies.
- `data_waiting` and `space_waiting` are sleeper counts, so a process or
  freer killed at the points the [waiter slot limits](#waiter-slots) name
  leaves one of them one too high for good. That costs a wake call on each
  send or receive; no wake is lost.
- A reader killed between adding 1 to `lossless_readers` and storing its
  `mode`, or a reader or freer killed between taking `mode` back and the
  subtraction, leaves `lossless_readers` one too high. The sender then
  runs the gate instead of skipping it and scans the reader table once
  every `capacity` sends, but no entry holds it back.
- The other limits of a waiter slot's claim and free hold for a reader
  entry and for the sender too (Waiter slots): a claimer killed before it
  stamps, a live claimer judged dead, a generation that wraps while a
  freer is stalled, and a late freer that clears the `start` of a new owner
  who started in the same clock tick. When a late freer clears a new
  owner's `start`, a reader or sender still frees its own record when it
  closes, because it checks only the owner word, which keeps its pid and
  generation. A live reader judged dead can also overwrite the `position`
  of the entry's next reader with its own late stores, until that reader's
  next receive stores its position again. Such late stores are reachable
  only through a chain: a claimer is judged dead while it claims, its late
  stamp stores land on the entry's next owner, and that owner then seals
  with the wrong stamps and is later judged dead while it lives.
- A sender claim killed before it stamps is not kept for good, since the
  grace above ends or replaces it, but a claimer that a debugger or
  `SIGSTOP` stops before its stamps for longer than the grace is judged
  dead while alive. A replacement sender is also judged, until it stamps,
  against the `sender_pidns` the dead sender left. A reader in that
  namespace looks the replacement's pid up in its own namespace, and when
  the replacement runs in another one, the reader can find no such process
  and end the stream under it; the replacement's seal then fails and
  `sender()` gives `status::ended`.
- A replacement sender in another pid namespace, killed after it changed
  the word to `claiming(own pid, g + 1)` and before its seal stores its
  stamps, leaves a claim with `sender_start` 0 and the dead sender's
  `sender_pidns`. On Linux a reader or sender in any other namespace than
  the one `sender_pidns` records counts that claim as alive, and the grace
  does not apply because `sender_pidns` is not 0. Nobody can then end or
  replace the stream until the segment is created again, as for a waiter
  slot whose claimer was killed before it stamps (see Waiter slots).
- A replacement sender killed after it cleared the dead sender's
  `sender_start` and before it changed the word leaves `owned(pid, g)` with
  `sender_start` 0. The dead sender is then judged by its pid alone, since
  its `sender_pidns` is not 0 and the grace does not apply. If another
  process has taken that pid, the dead sender counts as alive until the
  segment is created again: readers wait until their timeout and
  `sender()` gives `status::busy`.
- A waiting end spins for up to 1000 checks before it sleeps, which uses a
  CPU for that time whenever the timeout is above 0.

### Add and read metadata

On a box any process adds metadata versions, under the box's write lock.
On a stream only the sender adds them, never during a send on the same
sender, since the add reads `write_pos`. To add version
`v = metadata_head + 1` to an area (see Metadata), the writer:

1. Checks the document: inside the subset of Documents, and no longer than
   a third of the ring rounded down to a multiple of 8. A failure gives
   `status::range`, and a segment without a metadata area gives
   `status::metadata_full`; both write nothing.
2. On a box, takes the write lock as a write does (see Sequence lock). The
   version's position is the generation that the unlock leaves, one more
   than the generation before the lock. On a stream the position is
   `write_pos`.
3. Finds where the document goes: right after the newest version's
   document, its end rounded up to a multiple of 8, or at 0 when the
   document would pass the end of the ring there.
4. Checks that the older versions it overwrites can go: the version whose
   entry `v` takes, `v - entries`, and every version whose ring bytes the
   document covers. A box lets them go freely. A stream lets version `u` go
   only when no item still in the ring was sent under it: when version
   `u + 1` took effect at a position no later than `write_pos - capacity`,
   or when `u + 1` took effect at the same position as `u`, so that no item
   was sent under `u`, and every version older than `u` is gone or goes in
   this add. When version 1 took effect after position 0, the items sent
   before it count as a version older than 1, so version 1 goes only by the
   first condition. Without the condition on older versions a version could
   go while an older one stays, and the walk back from the head below would
   stop at the gap. Without the rule for version 1, it could go while an
   item sent before it is still in the ring, and a reader could not tell
   that item from one whose version was reclaimed. Otherwise the add gives
   `status::metadata_full` and writes nothing.
5. Stores `seq` 0 in the entry of each older version whose ring bytes it
   overwrites while its entry is kept, so the entry reads as reclaimed.
6. Stores the entry's `seq` as `2v + 1`, issues a release fence, copies the
   document into the ring, stores `version`, `position`, `offset` and
   `length`, stores `seq = 2v + 2` with release, and then
   `metadata_head = v` with release.
7. On a box, unlocks and wakes as after a write (see Wait and wake): the
   generation moves on by 1, and no field and no write count changes. On a
   stream the add wakes nobody; readers see a version when they look it up.

To read version `v`, a reader loads `seq` of entry `v % entries` with
acquire and checks that it is `2v + 2` and that `version` is `v`; a
version of 0, or any mismatch, gives `status::not_found`. It checks that
`offset + length` lies inside the ring, which gives `status::corrupt` while
`seq` is unchanged. It then copies the document, issues an acquire fence
and loads `seq` again. A change means the version was reclaimed during the
copy, and the read gives `status::not_found`. The latest version is the
one `metadata_head` names.

The version of the stream item at position `p` is the newest version whose
`position` is at most `p`. A reader finds it by walking back from
`metadata_head`, at most `entries` steps and usually one. Step 4 means that
an item still in the ring always finds its version, and that the stream
holds version 1 while an item sent before it is in the ring. The walk gives
`status::not_found` when a version it passes was reclaimed, or when `p`
comes before every version the area holds. Once an item has left the ring
its version can be reclaimed, so a reader that looks it up later can find
it gone. For a lossy or latest reader that can happen right after the
receive, when the sender overwrote the item just after the reader copied
it. The Python reader reports version 0 for an item sent before the first
version: while the stream still holds version 1, no version has been
reclaimed, so `status::not_found` then means the item came before every
version.

### Close and unlink

- Destroying a handle releases any waiter slot it holds, then unmaps its
  view and closes its OS handles, including the events it opened.
- `unlink(name)`: Linux `shm_unlink("/SBX:<name>")`; Windows does
  nothing.

## Implementation language

The library is C++20, header-only, in namespace `sharedbox`. `core.hpp`
holds what every kind of segment uses: results and errors, liveness, names,
mappings, the open step, waiter slots and the type codec. `box.hpp` holds
the box: its layout, the protocols and `handle`. `stream.hpp` holds the
stream: its layout, the protocols and `stream`, `stream_sender` and
`stream_reader`. `sharedbox.hpp` includes every kind and is the
header consumers include. Names are declared in the inline namespace
`sharedbox::v4`, which changes when the
C++ interface changes incompatibly, so code built against headers with
different inline namespaces can be linked into one program. Names in
`sharedbox::detail` may change without a new inline namespace, so shared
libraries build with hidden visibility to keep their copies apart. C
programs use it through `sharedbox_c.h`, whose `sbx_*` functions are not
versioned this way and are declared with hidden visibility outside
Windows.

- The layout structs are plain standard-layout types with integer members.
- Atomics: `std::atomic_ref` on those members. `static_assert`s require
  `std::atomic_ref<std::uint32_t>` and `std::atomic_ref<std::uint64_t>` to
  be always lock-free, because only lock-free atomics work on memory shared
  between processes; a fallback that takes a lock would keep that lock in
  one process. `std::atomic_ref::wait` and `notify_*` are not used, since
  implementations do not promise they work across processes, and
  `std::atomic` members are not used because the standard does not fix
  their size or layout. With `std::atomic_ref` the compiler emits the
  barriers each CPU needs, with one code path for every compiler.
- 64-bit little-endian targets only; the header refuses a big-endian
  target at compile time.
- No allocation on the read and write paths. No exceptions: every function
  that can fail returns `result<T>`, a value or an `error`. `result<T>` is
  the library's own class on C++20 and C++23 alike, with the part of the
  interface of `std::expected<T, error>` it needs (`has_value`,
  `operator bool`, `operator*`, `->`, `value`, `error`, `and_then`,
  `transform`, `or_else`, `value_or`); `value()` on an error calls
  `std::terminate`. An `error` holds the `status` (`code`), the OS error
  (`os`, the `errno` or `GetLastError()` value read where the OS call
  failed) and what the call found (`found`, see Attach). Every function
  returning a `result` is `[[nodiscard]]`, and the header builds with
  `-fno-exceptions`.
- Where the standard library has `std::expected` with
  `__cpp_lib_expected >= 202211L` (C++23), the free functions
  `to_expected(result<T>)` and `from_expected(std::expected<T, error>)`
  convert one into the other. Because `result` is never an alias and its
  definition does not depend on the C++ version, translation units built as
  C++20 and as C++23 can be linked into one program.

## `sharedbox.hpp`

```cpp
namespace sharedbox {
inline namespace v4 {

inline constexpr std::uint16_t layout_major = 2, layout_minor = 0;   // the format version, see Versioning rules
inline constexpr std::uint64_t box_magic = 0x5F584F425F584253;       // "SBX_BOX_"
inline constexpr std::uint64_t stream_magic = 0x4D5254535F584253;    // "SBX_STRM"
// Also: the layout constants handle_version, header_size, name_max, max_fields,
// max_capacity, max_waiter_slots, default_waiter_slots, record_alignment, page_size,
// max_timeout, default_lock_timeout, max_types_size,
// max_type_depth, max_mapping_size, first_described_kind, max_date_ordinal,
// unix_epoch_ordinal, micros_per_day, max_offset_minutes, literal_none through
// literal_enum, and the kind codes kind_bool, kind_int, kind_float, kind_str,
// kind_bytes, kind_ref, kind_complex through kind_decimal, kind_enum through
// kind_max_array, kind_attr and kind_timed, attr_settable and
// attr_request, publish_value, publish_timestamp and publish_setpoint,
// timed_mark, the timestamp a write replaces, and request_answers, request_error_size and request_arguments_at
// (see Encodings);
// the structs common_header, header, stored_field, waiter_slot, box_ref and
// type_head (see Layout); dl_dtype and literal_value, which type_view's dtype()
// and literal() return (see the list below); error, result<T> and unexpected (see
// Implementation language).

enum class status : int { ok = 0, exists = -1, not_found = -2, layout = -3, schema = -4,
                          corrupt = -5, lock_timeout = -6, timeout = -7, no_slot = -8,
                          range = -9, os = -10, kind_mismatch = -11, foreign = -12,
                          busy = -13, ended = -14, interrupted = -15, released = -16,
                          metadata_full = -17, unsupported = -18 };

struct field_spec { std::uint32_t offset; std::uint32_t capacity; std::uint8_t kind; };
struct value { std::uint16_t field; std::span<const std::byte> bytes; };
using seconds = std::chrono::duration<double>;
struct read_value { std::size_t len; std::uint64_t version; };
enum class wake { changed, interrupted };      // a timeout is status::timeout
struct metadata_spec { std::span<const std::byte> initial; std::uint64_t capacity; std::uint32_t versions; };
bool metadata_ok(std::span<const std::byte> doc) noexcept;
enum class request_outcome : std::uint8_t { pending, answered, failed, superseded, overwritten, server_exited };
struct request_reply { request_outcome outcome; std::uint32_t length; };

class handle {                                  // move-only; the destructor releases it
public:
    static result<handle> create(std::string_view name, std::span<const field_spec> fields,
                                 std::uint32_t record_size, std::uint64_t schema_hash,
                                 std::uint16_t waiter_slots, std::span<const value> initial,
                                 std::span<const std::byte> types = {},
                                 const metadata_spec &metadata = {});
    static result<handle> create_unpublished(std::string_view name, std::span<const field_spec> fields,
                                             std::uint32_t record_size, std::uint64_t schema_hash,
                                             std::uint16_t waiter_slots, std::span<const value> initial,
                                             std::span<const std::byte> types = {},
                                             const metadata_spec &metadata = {});
    result<void> publish() noexcept;
    static result<handle> open(std::string_view name, seconds timeout);
    static result<handle> from_capsule(sbx_handle *capsule);
    result<handle> duplicate() const;
    sbx_handle *to_capsule() &&;

    std::string_view name() const noexcept;
    std::uint16_t field_count() const noexcept;
    const field_spec &field(std::uint16_t index) const noexcept;
    type_view field_type(std::uint16_t index) const noexcept;
    std::span<const std::byte> types_table() const noexcept;
    std::uint32_t record_size() const noexcept;
    std::uint64_t schema_hash() const noexcept;
    std::uint64_t create_id() const noexcept;
    std::uint16_t waiter_slots() const noexcept;
    std::uint16_t minor_version() const noexcept;
    std::uint16_t major_version() const noexcept;
    void *base() const noexcept;
    std::uint64_t size() const noexcept;

    result<void> set_lock_timeout(seconds timeout) noexcept;
    result<read_value> read(std::uint16_t field, std::span<std::byte> buf) const;
    result<std::uint64_t> read_record(std::span<std::byte> buf) const;
    result<read_value> read_used(std::uint16_t field, std::span<std::byte> buf) const;
    result<read_value> read_used(std::uint16_t field, std::span<std::byte> head,
                                 std::span<std::byte> rest) const;
    result<std::uint64_t> read_record_used(std::span<std::byte> buf) const;
    result<read_value> read_large(std::uint16_t field, std::span<std::byte> buf) const;
    result<std::uint64_t> read_record_large(std::span<std::byte> buf) const;
    result<void> write_large(std::span<const value> values, seconds lock_timeout);
    result<std::uint64_t> write_large(std::span<const value> values, std::span<const std::byte> doc,
                                      seconds lock_timeout);
    std::span<const std::byte> payload(std::uint16_t field, std::span<const std::byte> record) const noexcept;
    result<void> write(std::span<const value> values, seconds lock_timeout);
    result<std::uint64_t> write(std::span<const value> values, std::span<const std::byte> doc, seconds lock_timeout);
    std::uint64_t generation() const noexcept;
    std::uint64_t version(std::uint16_t field) const noexcept;
    std::uint32_t writer_pid() const noexcept;
    result<void> force_unlock() noexcept;

    result<record_write> begin_record_write(seconds lock_timeout);
    std::span<std::byte> held_bytes(const record_write &w, std::uint16_t field) const;
    result<void> write_held(const record_write &w, std::span<const value> values);
    void end_record_write(const record_write &w, std::span<const std::uint16_t> changed) noexcept;
    void abort_record_write(const record_write &w) noexcept;

    result<std::uint16_t> register_waiter();
    void release_waiter(std::uint16_t slot) noexcept;
    bool waiter_held(std::uint16_t slot) const noexcept;
    std::uint32_t sleepers() const noexcept;
    result<wake> wait(std::uint16_t slot, std::uint64_t last_generation, seconds timeout);
    result<void> interrupt(std::uint16_t slot);

    std::uint64_t metadata_head() const noexcept;
    result<std::uint32_t> metadata_length(std::uint64_t version) const;
    result<std::uint32_t> read_metadata(std::uint64_t version, std::span<std::byte> out) const;
    result<std::uint64_t> add_metadata(std::span<const std::byte> doc, seconds lock_timeout);

    result<std::uint64_t> request_send(std::uint16_t field, std::span<const std::byte> arguments,
                                       seconds lock_timeout);
    result<std::uint64_t> request_take(std::uint16_t field, std::span<std::byte> arguments, seconds lock_timeout);
    result<void> request_answer(std::uint16_t field, std::uint64_t number, bool ok,
                                std::span<const std::byte> bytes, seconds lock_timeout);
    result<request_reply> request_answer_of(std::uint16_t field, std::uint64_t number, std::span<std::byte> out,
                                            bool check_server) const;
    result<void> serve_claim(std::uint16_t field, seconds lock_timeout);
    result<void> serve_release(std::uint16_t field, seconds lock_timeout);

    result<void> attr_publish(std::uint16_t field, std::uint8_t parts, std::span<const std::byte> bytes,
                              seconds lock_timeout);
    result<void> attr_read(std::uint16_t field, std::span<std::byte> out) const;
    result<std::uint64_t> attr_published(std::uint16_t field) const;
    std::uint32_t attr_value_at(std::uint16_t field) const noexcept;
};

result<void> unlink(std::string_view name) noexcept;
result<common_header> inspect(std::string_view name) noexcept;
enum class segment_state { missing, running, creator_exited };
result<segment_state> segment_status(std::string_view name, seconds wait = seconds(1.0)) noexcept;

}  // namespace v4
}  // namespace sharedbox
```

Every function returning `result` is `[[nodiscard]]`. `handle` also has
`lock`, `unlock`, `set_wait_hooks` and `set_wait_cancel`, which the tests
and the Python extension use. `set_wait_cancel` takes a flag that ends
every wait for another writer's lock, as timed out, once it is true.

The header also declares these names:

- `type_view` and `handle::field_type(index)`: a field's type, read from
  its description. `holds_unknown()` is true for a type of a kind the
  header does not know, or with a member of such a kind at any depth.
  `handle::types_table()` returns the table's bytes. For an `attr`,
  `attr_flags()` gives its flags byte, and `value_offset()`,
  `timestamp_offset()` and `setpoint_offset()` give where each part starts
  in the field, 0 for a part the `attr` lacks.
- `time_value`, `datetime_value` and `timedelta_value`, with an
  `encode_*` and a `decode_*` function for each, and the same pair for
  `complex`, `date`, `uuid`, `flag` and enum and literal positions
  (`encode_position`, `decode_position`). `decode_bool`, `decode_present`,
  `decode_tag` and `decode_length` have no encoder.
- `handle::major_version()`, the format major of the segment.
- The constants `first_described_kind`, `max_date_ordinal`,
  `unix_epoch_ordinal`, `micros_per_day`, `max_offset_minutes` and
  `literal_none` through `literal_enum`, and the structs `type_head`,
  `dl_dtype` and `literal_value`.
- `handle::read_used`, which copies only the used part of a list, set,
  dict or `max_array` field, and its overload that copies the field's head
  (the length, or the shape line) into one buffer and the bytes in use after
  it into another; `read_large`, `read_record_large` and `write_large`, which
  copy a large value, running the wait hooks once around the copy.
- `set_add`, `set_contains`, `set_erase`, `dict_put`, `dict_find` and
  `dict_erase` (in `bounded.hpp`), which change or search the bytes of a set
  or dict field in the caller's copy of a record or item: the field's `u32`
  length, then its slots. Each takes those bytes, the field's `type_view`
  and the element, or the key and the value. A change stores the element or
  key with its padding and unused bytes zero, `-0.0` as `0.0` and the fold
  bit of a naive time or datetime 0, so the Python side finds it. `set_add`,
  `set_contains`, `set_erase` and `dict_erase` return a `bool`, `dict_find`
  the slot of the key or an empty optional, and `dict_put` nothing.
  `status::range` is a type of another kind, a type that is or holds a
  kind the header does not know (see
  [Versioning rules](#versioning-rules)), a field, element, key or value
  of another size, a new element or key in a full set or dict, or one Python
  refuses (a NaN, a NaT, an aware time, a presence byte of 2 or a `str` over
  its capacity); a search or removal reports such an element as not found.
  `status::corrupt` is a length above the capacity and `status::os` a copy of
  the element or key that cannot be allocated.
- A `types` parameter on `handle::create` and `handle::create_unpublished`:
  the description table, empty by default.
- A `metadata` parameter on `handle::create` and
  `handle::create_unpublished`, a `metadata_spec`: `initial` is the
  document of version 1, none when empty; `capacity` is the ring's size in
  bytes, rounded up to a multiple of 8, and 0 for no metadata area;
  `versions` is the number of entries, 2 to 65535. `status::range` for a
  capacity above what an area of `u32` size holds, a ring below 24 bytes,
  a version count out of range, an initial document outside the subset or
  longer than a third of the ring, or an initial document with a capacity
  of 0. `metadata_ok` is the subset check of Documents.
- The inline namespace is `v4`.

- `status`: `ok`, and one code per error the Python side raises, so the
  extension maps each to its exception class. `exists`: the name is taken.
  `not_found`: no mapping under the name, or one that never becomes a box
  within the timeout. `layout`: another `layout_major`.
  `kind_mismatch`: the name holds a segment of another kind.
  `foreign`: the magic is not one this library knows, so the segment was
  made by another version of `sharedbox` or is not a `sharedbox` segment.
  `schema` is kept for callers that compare schema hashes. `corrupt`: a header or field
  table that fails the attach checks. `lock_timeout`, `timeout`, `no_slot`:
  see Protocols. `range`: an argument out of range. `os`: an OS call
  failed, and the error's `os` holds its `errno` or `GetLastError()`.
  `busy`: the sender is held by a running process. `ended`: the stream's
  sender closed or died and every published item was received.
  `interrupted`: a stream wait ended by `interrupt()`. `metadata_full`: an
  add to a segment without a metadata area, or to a stream whose ring
  still holds an item sent under a version the add would overwrite.
  `unsupported`: a kind this version does not know, which the error's
  `found` names; see [Versioning rules](#versioning-rules).
- `create` and `write` take raw bytes in the record encoding, without the
  length prefix of `str`, `bytes` and `Decimal`; converting language values
  stays in each binding.
- `open` takes no schema hash; callers compare `schema_hash()` with their
  own. Its `timeout`, in `(0, 86400]`, only bounds the wait for a creator
  (the Python extension passes at most 1 s). Reads use a lock timeout of
  5 s until `set_lock_timeout` changes it; `write` takes its own.
- `read` returns `read_value`. When the stored value is longer than `buf`,
  nothing is copied and `len` says how long it is; a buffer of the field's
  capacity always fits. `read_record` copies every field from one moment
  and returns the generation of that moment; `payload` finds a field in
  such a copy. `read_record_used` does the same and copies only the bytes
  each field uses, which are the length and the bytes of a `str`, `bytes`
  or `Decimal`, the length and the slots in use of a list, set or dict, and
  the shape line and the elements of a `max_array`. It leaves the other
  bytes of `buf` as they were, so it costs what the stored values cost,
  not the room the fields reserve.
- `inspect(name)` copies the common line of a published segment of any
  kind, without waiting and without the checks of `open`. The Python
  extension uses it to name the layout of a segment it refuses and the
  creator in `SegmentExistsError`.
- `segment_status(name, wait)` says whether a segment of any kind is
  called `name` and whether its creator still runs. It waits up to `wait`
  for a segment being created and counts one still unpublished as
  `missing`. A creator it cannot judge, in another pid namespace or with a
  start time it cannot read, counts as `running`. A `layout_major`
  other than 2 is `status::layout`, with `found` as `open` gives it, and a
  `wait` that is negative, not a number or above 86400 s is
  `status::range`.
- `duplicate()` makes a second handle with its own mapping from this
  handle's OS handle (`dup` and `mmap` on Linux, `DuplicateHandle` and
  `MapViewOfFile` on Windows), not from the name, so it works after
  `unlink()`.
- `minor_version()` is the lower of the segment's `layout_minor` and the
  `layout_minor` of the headers the caller was compiled with.
- Shared memory that never becomes a box within the timeout is
  `status::not_found`.
- `metadata_head()` is the newest metadata version, 0 when there is none or
  the box has no metadata area. `metadata_length` and `read_metadata` give
  `status::not_found` for a version the box no longer holds or has not
  added yet, and for a box without a metadata area, and `status::corrupt`
  for an entry that places its document outside the ring. `read_metadata`
  copies the document into `out` and returns its length, and gives
  `status::range` for an `out` shorter than the document. Metadata is read
  without the write lock.
- `add_metadata` adds `doc` as the next version and returns it, as one
  write under the write lock (see Add and read metadata): the generation
  moves on by 1 and waiters wake, but no field and no write count changes.
  `status::metadata_full` for a box without a metadata area,
  `status::range` for a document outside the subset or longer than a third
  of the ring, and `status::lock_timeout` as for `write`. A refused add
  leaves the generation as it was.
- `write(values, doc, lock_timeout)` writes `values` as `write` does and
  adds `doc` as the next version in the same write: one generation, so a
  reader sees the values and the version together. It returns the version,
  and gives the statuses of `write` and of `add_metadata`. A refused
  document writes no field. `write_large(values, doc, lock_timeout)` is the
  same write for large values, running the wait hooks once around it.
- `begin_record_write` takes the write lock, waiting at most
  `lock_timeout`, and returns a `record_write` that holds it across any
  number of stores, for a write computed from what the record holds.
  `held_bytes` is a field's whole slot in the record, its 4-byte length
  included for `str`, `bytes` and `Decimal`, and empty for a field past
  `field_count()`; read it to see the field, or copy it to restore it
  later. `write_held` checks and stores `values` as `write` does, `Timed`
  stamps included, without locking or counting, and gives `status::range`
  for a value `write` refuses, storing nothing. `end_record_write` counts
  one write for each field in `changed`, which must hold distinct field
  indices below `field_count()`, then unlocks and wakes waiters.
  `abort_record_write` unlocks without counting and wakes nobody. The
  generation still moves by one, and watchers, which compare write counts,
  report nothing. A caller that wrote fields copies their saved slots back
  first. Every record write ends with exactly one of the two.
- `request_send`, `request_take`, `request_answer`, `request_answer_of`,
  `serve_claim` and `serve_release` are the steps of the request protocol on
  an `attr` field with a request part (see The request protocol).
  `request_send` takes the bytes from offset 48 to `answers`, and
  `request_take` copies them into a span of that size. `request_answer`
  takes the result at its exact size when `ok`, otherwise the error text.
  `request_answer_of` copies the result or the error text into `out`, which
  holds at least the larger of the result's size and 256 bytes, and
  `request_reply::length` gives how many bytes it copied. Each gives
  `status::range` for a field that is not an `attr` with a request part or
  for a span of the wrong size, and the steps that take the lock give
  `status::lock_timeout` as `write` does.
- `attr_publish` writes the parts of a field's value part that its `parts`
  argument names, a bit of `publish_value` (1), `publish_timestamp` (2) and
  `publish_setpoint` (4) each, from `bytes`, which holds `[value_at, size)`
  of the field with each part at its own offset. Under the write lock it
  copies the named parts, stamps a value named without a timestamp, or with
  `timed_mark` as its timestamp, with the system clock in
  nanoseconds since the Unix epoch, adds 1 to `published`, counts one write
  of the field and wakes the waiters. It gives `status::range`, writing
  nothing, for a field that is not an `attr`, a part the `attr` lacks, a
  timestamp named without the value, no part at all or `bytes` of another
  size. `attr_read` copies the same `[value_at, size)` range into `out` from
  one moment, without the lock, and gives `status::range` for a field that
  is not an `attr` or has no value part, or an `out` of another size.
  `attr_published` reads `published` alone the same way, and gives
  `status::range` for the same fields. When the bytes `attr_publish` or
  `attr_read` copies are `large_copy` or more, it runs the wait hooks once
  around the copy, as `write_large` and `read_large` do. `attr_value_at`
  gives the offset in the field where the value part starts, which is the
  field's size minus the size of `attr_read`'s `out`, or
  `detail::attr_absent` for a field that is not an `attr` or has no value
  part.
- Thread safety: every member function may be called from several threads
  on one handle. Destroying or moving a handle must not overlap another
  call on it.
- Known limit: on Linux every open handle keeps the mapping's file
  descriptor, so about 1000 open boxes reach the default `ulimit -n` of
  1024.

### `stream.hpp`

```cpp
inline constexpr std::uint32_t stream_header_size = 256;
inline constexpr std::uint64_t min_stream_capacity = 2;
inline constexpr std::uint32_t max_stream_readers = max_waiter_slots - 1;   // 4095
inline constexpr std::uint64_t max_stream_size = std::uint64_t{1} << 46;
inline constexpr double liveness_delay = 0.1;       // seconds a wait lasts before it checks for dead processes
inline constexpr unsigned spin_before_sleep = 1000; // checks a waiting end makes before it sleeps

enum class read_mode : std::uint32_t { lossless = 1, lossy = 2, latest = 3 };
enum class start_at { newest, oldest };
enum class on_full { wait, release };

struct received { std::uint64_t position; std::uint64_t missed; };
struct reader_info { std::uint64_t position; read_mode mode; std::uint32_t pid; };

class stream_sender {                       // move-only; the destructor closes it
public:
    std::uint64_t item_size() const noexcept;
    result<std::uint64_t> send(std::span<const std::byte> item, seconds timeout,
                               on_full policy = on_full::wait);
    template <class F> requires std::is_nothrow_invocable_v<F &, std::span<std::byte>>
    result<std::uint64_t> send_with(F &&fill, seconds timeout, on_full policy = on_full::wait);
    result<std::span<std::byte>> begin(seconds timeout, on_full policy = on_full::wait);
    result<std::uint64_t> publish() noexcept;
    result<std::uint64_t> add_metadata(std::span<const std::byte> doc);
    result<void> can_add_metadata(std::span<const std::byte> doc) const;
    void abandon() noexcept;
    result<void> interrupt();
    void close() noexcept;
};

class stream_reader {                       // move-only; the destructor closes it
public:
    read_mode mode() const noexcept;
    std::uint64_t position() const noexcept;
    std::uint64_t missed() const noexcept;
    std::uint64_t item_size() const noexcept;
    result<received> receive(std::span<std::byte> out, seconds timeout);
    template <class F> requires std::is_nothrow_invocable_v<F &, std::span<const std::byte>>
    result<received> receive_with(F &&copy, seconds timeout);
    result<received> fetch(std::uint64_t position, std::span<std::byte> out, seconds timeout);
    template <class F> requires std::is_nothrow_invocable_v<F &, std::span<const std::byte>>
    result<received> fetch_with(std::uint64_t position, F &&copy, seconds timeout);
    result<void> interrupt();
    result<std::uint64_t> metadata_version_at(std::uint64_t position) const;
    void close() noexcept;
};

class stream {                              // move-only; the destructor releases it
public:
    static result<stream> create(std::string_view name, std::span<const std::byte> types,
                                 const stored_field &item, std::uint64_t capacity,
                                 std::uint32_t max_readers, std::uint64_t schema_hash,
                                 const metadata_spec &metadata = {});
    static result<stream> open(std::string_view name, seconds timeout);
    static result<stream> from_capsule(sbx_handle *capsule);
    result<stream> duplicate() const;
    sbx_handle *to_capsule() &&;

    std::string_view name() const noexcept;
    std::uint64_t schema_hash() const noexcept;
    std::uint64_t create_id() const noexcept;
    std::uint64_t capacity() const noexcept;
    std::uint32_t max_readers() const noexcept;
    std::uint16_t major_version() const noexcept;
    std::uint16_t minor_version() const noexcept;
    std::uint64_t item_size() const noexcept;
    type_view item_type() const noexcept;
    std::span<const std::byte> types_table() const noexcept;
    void *base() const noexcept;
    std::uint64_t size() const noexcept;
    result<stream_sender> sender();
    result<stream_reader> reader(read_mode mode, start_at start);
    std::uint64_t write_position() const noexcept;
    bool ended() const noexcept;
    std::uint32_t sender_pid() const noexcept;
    std::uint64_t metadata_head() const noexcept;
    result<std::uint32_t> metadata_length(std::uint64_t version) const;
    result<std::uint32_t> read_metadata(std::uint64_t version, std::span<std::byte> out) const;
    std::size_t readers(std::span<reader_info> out) const noexcept;
};
```

The header also declares the structs `stream_header` and `reader_entry` (see
Stream layout). Every function returning a `result` is `[[nodiscard]]`.

- `stream::create` takes the item as an entry, a `stored_field` at offset 0
  with the kind and `extra` set, and the description table `types` that
  entry refers to. It sets the entry's span from the kind and the
  description and stores the entry in the header; a nonzero size is
  checked instead. `status::range` for a name that breaks the rules, an
  item offset other than 0, a `capacity` below 2, a `max_readers` outside
  1 to 4095, a table that does not parse, an item of an unknown kind or
  holding one, a size that differs from its kind's, or a shape whose slots
  would pass 2^46 bytes; `status::exists` if the name is taken.
- `stream::open` compares nothing: the caller compares `schema_hash()` with
  its own. Its errors are those of Attach, and `status::corrupt` for an
  item type or slot size that does not fit.
- `stream::from_capsule` takes over a handle made by another build, such as
  the one in a `"sharedbox_stream"` capsule. It checks the segment at
  `capsule->base` as `open` does, so a box's handle gives
  `status::kind_mismatch`, and gives `status::range` for a null handle, a
  null `release`, `base` or `name`, a `handle_version` of 0 or a name that
  breaks the rules. On success it clears `capsule->release`, and destroying
  the stream calls the release it had.
- `duplicate` gives a stream with its own mapping of the same segment,
  checked again as `open` checks it, claiming no sender and opening no
  reader; `status::range` for a stream made by `from_capsule`.
- `major_version` and `minor_version` give the segment's format version as
  open checked it, the minor no higher than this header's.
- `to_capsule` gives a heap `sbx_handle` that owns the stream, whose
  `layout_major` and `layout_minor` are `major_version()` and
  `minor_version()`; its
  `release` destroys the stream and the caller deletes the struct.
  `nullptr` when memory runs out, leaving the stream as it was.
- `sender` gives `status::busy` while a running process holds the sender,
  `status::ended` once a sender has closed the stream or a reader ended it,
  `status::no_slot` when no waiter slot is free, `status::range` for an
  item that is, or holds, a kind this version does not know (see
  [Versioning rules](#versioning-rules)), and `status::corrupt` for a
  sender's word in no known state.
- `reader` gives `status::no_slot` when `max_readers` readers are open or no
  waiter slot is free.
- `send` copies `item_size()` bytes into the next slot and returns its
  position. `send_with` calls `fill` with the slot's `item_size()` bytes
  instead; `fill` must not throw or call the sender. Both give
  `status::timeout` while a lossless reader is a full ring behind (at once
  for a timeout of 0), `status::interrupted` after `interrupt()`, and
  `status::range` for a sender that is closed, used from a child of `fork`
  or given an item of the wrong size. Under `on_full::release`, a timeout
  releases the lossless readers that hold the send back and sends instead
  (see Send and receive).
- `begin` reserves the next slot as `send` does and returns its
  `item_size()` bytes to fill in place, which stay valid until `publish` or
  `abandon`. It gives the status codes `send` gives, except the one for an
  item of the wrong size. `publish` publishes the slot and returns its
  position, and `abandon` gives it up. While a reservation is open, `begin`,
  `send` and `send_with` give `status::busy`. `publish` gives
  `status::range` without a reservation, for a closed sender and in a child
  of `fork`. `close` gives an open reservation up.
- `receive` copies the next item into `out` and returns its position and the
  number of items this reader skipped since its previous receive (always 0
  for a lossless reader). `receive_with` calls `copy` with the item's bytes
  in the slot; the sender may change them during the call, so `copy` must
  only copy and must not throw. `status::timeout` when no item arrives in
  time (at once for 0), `status::ended` once the sender has closed or died
  and every published item was received, `status::interrupted` after
  `interrupt()`, and `status::range` for an `out` shorter than `item_size()`.
  A lossless reader that a sender released gets `status::released`, already
  moved to the newest item, so its next receive works.
- `fetch` copies the item at `position` into `out`, waiting as `receive`
  does until the sender has sent it, and `fetch_with` calls `copy` under the
  same rule as `receive_with`. Neither moves the reader: `position()` and
  `missed()` stay as they were, and a release is reported by the next
  receive. The item is whole when its slot's `seq` reads `2 * position + 2`
  before and after the copy. `write_pos` is read before that check, and
  because the sender stores `write_pos` only after it publishes, a failed
  check with `write_pos` above `position` means a later item overwrote the
  slot. The call then gives `status::not_found`, with `found` set to the
  oldest position the ring held: `write_pos - capacity` or 0, but at least
  `position + 1`, because a reservation in progress or abandoned ends the
  item `write_pos - capacity` before `write_pos` moves. It gives
  `status::ended` when the sender closed or died without sending the item,
  and `status::range` for a position above `(UINT64_MAX - 2) / 2`, where
  `2 * position + 2` would wrap.
- `missed()` counts the items this reader skipped. For a lossless reader it
  counts the items lost to releases, and the count of one release is
  `missed()` after the call that gave `status::released` minus `missed()`
  before it.
- `interrupt` ends the wait in progress with `status::interrupted`. Sent
  while nothing waits, it ends the next wait. It must not overlap `close`.
- `close` on the sender ends the stream for good. `close` on a reader frees
  its entry.
- `write_position()` is the number of items sent. `readers(out)` fills `out`
  with the open readers, as many as fit, and returns how many are open.
- `stream::create` takes a `metadata_spec` as `handle::create` does and
  places the area after the description table; version 1 takes effect at
  position 0. `metadata_head`, `metadata_length` and `read_metadata` work as
  on a `handle`.
- `stream_sender::add_metadata` adds `doc` as the next version, in force
  from the item the next send publishes, and returns it. It wakes nobody.
  `status::metadata_full` for a stream without a metadata area, and while
  an item still in the ring, or yet to be sent, needs a version the add
  would overwrite; an add after enough further sends succeeds.
  `status::range` for a document outside the subset or longer than a third
  of the ring, for a closed sender, and in a child of `fork`. It must not
  overlap a send on the same sender.
- `stream_sender::can_add_metadata(doc)` gives the status `add_metadata(doc)`
  would give now, and writes nothing. The answer holds until the next send
  or add on the same sender.
- `stream_reader::metadata_version_at(position)` is the version in force at
  an item's position, such as the one `receive` returned: the newest
  version added at or before it. `status::not_found` when that version was
  reclaimed, when the position comes before every version the stream
  holds, and for a stream without a metadata area.
- Calls on one sender or one reader must not overlap, except `interrupt`
  and `stream_reader::metadata_version_at`, which must not overlap `close`;
  a reservation is not a call, so other calls may come between `begin` and
  `publish`.
  Senders and readers must not outlive the `stream` that made them.

### Capsule handle

`sbx_handle` is the struct a capsule holds. It is plain C data with function
pointers, declared in `sharedbox_c.h` and included by `core.hpp`, and the same for every kind,
because it passes between extensions compiled separately, possibly with
different compilers and standard libraries. No C++ standard-library type
crosses the capsule.

```c
typedef struct sbx_handle {
    uint16_t layout_major, layout_minor;
    uint32_t handle_version;              /* 1; grows by appending fields */
    void    *base;                        /* this handle's own mapping */
    uint64_t size;
    const char *name;                     /* the segment name, for slot events */
    void   (*release)(struct sbx_handle *);
    void    *private_data;                /* owned by the build that made the handle */
} sbx_handle;
```

- `private_data` belongs to the build that made the handle, and only that
  build's `release` reads it.
- A consumer never reads another build's `private_data`. It takes the handle
  with `handle::from_capsule` (or `sbx_import`) for a box and `stream::from_capsule` for a stream. It does not wait for `magic`:
  it loads it once and returns `status::corrupt` if it is not set or `size` is
  below 4096, then runs steps 3 and 4 of Attach on the segment at `base`, which
  includes the kind and version checks. It keeps its own copy of the struct and
  of the field table or item type, and checks no schema: the consumer compares
  `schema_hash()`. On success it clears the capsule struct's `release`, and
  destroying the new handle calls the producer's `release`. The consumer's
  handle opens slot events by `name` when it first waits.
- `to_capsule()` moves a box handle or a stream to the heap and returns a new `sbx_handle`
  whose `release` destroys it; the caller deletes the struct afterwards.
- The Python extension's capsule destructor deletes the struct while the
  capsule is named `"sharedbox_box"` or `"used_sharedbox_box"`, or
  `"sharedbox_stream"` or `"used_sharedbox_stream"`, and calls `release`
  only under the unused name.

## `sharedbox_c.h`

`include/sharedbox/sharedbox_c.h` is a minimal C99 interface, documented as
"minimal, may be removed in a future major version". Removing it would only
delete code: a semver major step for the headers, with no change to the
layout.

```c
#define SBX_OK 0                 /* SBX_E_* have the values of sharedbox::status */
typedef struct sbx_value { uint16_t field; const void *data; size_t len; } sbx_value;

int      sbx_open(const char *name, double timeout, sbx_handle *out);
int      sbx_import(sbx_handle *capsule, sbx_handle *out);
int      sbx_read(const sbx_handle *h, uint16_t field, void *buf, size_t cap,
                  size_t *len, uint64_t *version);
int      sbx_write(sbx_handle *h, const sbx_value *values, size_t n, double lock_timeout);
uint64_t sbx_schema_hash(const sbx_handle *h);
void     sbx_release(sbx_handle *h);
uint64_t sbx_metadata_head(const sbx_handle *h);
int      sbx_read_metadata(const sbx_handle *h, uint64_t version, void *out, size_t cap,
                           size_t *len);
int      sbx_add_metadata(sbx_handle *h, const void *doc, size_t len, double lock_timeout,
                          uint64_t *version);
```

- It holds `sbx_handle`, `sbx_value`, the status codes, the nine functions
  above, the typed functions and the set and dict functions below. Creating,
  waiting, `interrupt`, `force_unlock` and `unlink` are in the C++ API only.
- The status codes are `SBX_E_EXISTS` (-1) to `SBX_E_OS` (-10), then
  `SBX_E_KIND` (-11) and `SBX_E_FOREIGN` (-12), the values of
  `status::kind_mismatch` and `status::foreign`, and `SBX_E_BUSY` (-13),
  `SBX_E_ENDED` (-14) and `SBX_E_INTERRUPTED` (-15), the values of
  `status::busy`, `status::ended` and `status::interrupted`, and
  `SBX_E_METADATA_FULL` (-17) and `SBX_E_UNSUPPORTED` (-18), the values of
  `status::metadata_full` and `status::unsupported`. Streams
  have no C functions. `sbx_open` and `sbx_import` return `SBX_E_KIND` for a
  segment of another kind and `SBX_E_FOREIGN` for a magic they do not know (see
  Attach). A C caller gets the code only, without the `error`'s OS error and
  `found`.
- `sbx_field_desc` returns a field's kind code and its description's
  bytes. `sbx_read_*` and `sbx_write_*` exist for `complex`, `float16`,
  `float32`, `date`, `time`, `datetime`, `timedelta`, `uuid`, enum and
  literal positions (`position`), flag bits (`flag`) and an optional's
  presence (`present`, read only). A read gives `SBX_E_RANGE` for a field
  of another kind and `SBX_E_CORRUPT` for a stored value no Python value
  has; a write gives `SBX_E_RANGE` for a value out of range.
- `sbx_set_add`, `sbx_set_contains`, `sbx_set_erase`, `sbx_dict_put`,
  `sbx_dict_find` and `sbx_dict_erase` call the functions of the same name
  in `sharedbox.hpp` on the bytes of a top-level set or dict field in the
  caller's own copy, such as `sbx_read` gives, and never touch the box. They
  return `SBX_OK` or the code of the C++ function's status, and
  `SBX_E_RANGE` also for a handle not made by `sbx_open` or `sbx_import`, a
  field index out of range, a field of another kind and a null pointer. The
  answer of a call goes to `*added`, `*found` or `*erased` as 1 or 0;
  `sbx_dict_find` also writes the slot of a key it finds to `*slot`, unless
  `slot` is NULL, and `sbx_dict_put` gives no answer. The caller stores a
  change with `sbx_write` of the length and the slots in use.
- `sbx_read_float16` and `sbx_read_float32` give a `float`;
  `sbx_write_float16` and `sbx_write_float32` take a `double`, round it to
  the field's width, and give `SBX_E_RANGE` for a finite value past it. NaN
  and the infinities are stored as they are. The integer kinds,
  `complex64` and `datetime64` hold plain C types, which `sbx_read` and
  `sbx_write` copy.
- `sbx_time` and `sbx_datetime` hold `int64_t micros`, `int16_t
  offset_minutes` and `uint8_t naive, fold`; `sbx_timedelta` holds
  `int32_t days, seconds, microseconds`. A `sbx_time` counts microseconds
  since midnight in wall-clock time; a `sbx_datetime` counts microseconds
  since 1970-01-01T00:00, wall time when naive and UTC when aware.
- Each function converts its arguments and calls `sharedbox.hpp`.
  `sbx_open` fills `out` with a handle whose `private_data` holds a
  `sharedbox::handle` and whose `release` deletes it. `sbx_import` wraps a
  capsule's handle through `handle::from_capsule`.
- `sbx_read`, `sbx_write` and `sbx_schema_hash` accept only handles made
  by `sbx_open` or `sbx_import`; for any other, `sbx_read` and `sbx_write`
  return `SBX_E_RANGE` and `sbx_schema_hash` returns 0. `sbx_write` also
  returns `SBX_E_RANGE` for a field that is, or holds, a kind the header
  does not know (see [Versioning rules](#versioning-rules)), and
  stores a `timed` value's mark as the time of the write. An `attr` field's
  bytes move as they are, at the field's full size, without the request
  protocol or the publish step. When the stored
  value is longer than `cap`, `sbx_read` copies nothing, sets `*len` and
  returns `SBX_E_RANGE`. `sbx_release` releases any handle.
- `sbx_metadata_head` returns the box's newest metadata version, 0 when it
  has none or `h` was not made by `sbx_open` or `sbx_import`.
  `sbx_read_metadata` copies the document of `version` into `out`; when the
  document is longer than `cap` it copies nothing, sets `*len` to its
  length and returns `SBX_E_RANGE`. It returns `SBX_E_NOT_FOUND` when the
  box does not hold that version, and `len` may be `NULL`.
  `sbx_add_metadata` adds the document as the next version, as one write
  under the write lock, and stores the new version in `*version` unless
  that is `NULL`. The document is one CBOR value of the subset of
  Documents: `SBX_E_RANGE` for one outside it or longer than a third of
  the ring, `SBX_E_METADATA_FULL` for a box without a metadata area, and
  `SBX_E_LOCK_TIMEOUT` when the lock is not free within `lock_timeout`
  seconds. Both return `SBX_E_RANGE` for a handle not made by `sbx_open`
  or `sbx_import`.
- The implementation, `include/sharedbox/sharedbox_c.cpp`, needs a C++20
  compiler: a C program compiles that one file with its C++ compiler next
  to its own sources, and the CMake target `sharedbox::c` adds it for
  them. One source file rather than a static library in the wheel,
  because a static library is tied to the compiler and C runtime that
  built it.

## The PyCapsule interface

```python
class Parcel(SharedBox, identity="post/parcel/1", max_waiters=64):
    weight: float
    count: int


with Parcel(0.5, 0) as parcel:
    printer.run(parcel)  # an extension that supports sharedbox
```

The dunder is a protocol for library authors, as `__arrow_c_array__` and
`__dlpack__` are: Python users pass the box to a consuming library, which
calls it. A capsule is an opaque pointer Python code cannot use, so there is
no Python-level export method.

- `SharedBox.__sharedbox_box__(self, max_version=None, **kwargs)` returns
  a PyCapsule named `"sharedbox_box"` holding a heap-allocated
  `sbx_handle` made by `duplicate()` and `to_capsule()`, so it works after
  `unlink()`.
- `max_version` is `(major, minor)`; a major the box does not have raises
  `BufferError`, and the minor is not compared. `None` means the current
  version. Any other keyword raises `NotImplementedError`.
- A consumer that takes the handle renames the capsule
  `"used_sharedbox_box"` and releases the handle itself.
- `release` unmaps and closes OS handles only: no Python objects, no GIL,
  so it may run on any thread and after interpreter shutdown. `box.close()`
  and the handle never affect each other. On Windows the segment stays
  alive while a handle is held.
- `sharedbox.get_include()` returns the folder holding
  `sharedbox/sharedbox.hpp`, `sharedbox/python.hpp`, `sharedbox/sharedbox_c.h`
  and `sharedbox/sharedbox_c.cpp` in the installed package.
- `sharedbox.SupportsSharedBox` is a `typing.Protocol` with
  `__sharedbox_box__`, for annotations in consuming libraries.
- `sharedbox._native.LAYOUT_VERSION` is `(2, 0)`, the format version.

A stream has the same protocol under its own names:

- `SharedStream.__sharedbox_stream__(self, max_version=None, **kwargs)`
  returns a PyCapsule named `"sharedbox_stream"` holding a heap-allocated
  `sbx_handle` made by `stream::duplicate()` and `stream::to_capsule()`,
  so it works after `close()` and `unlink()`. Its `layout_major` and
  `layout_minor` are the segment's format version, the minor no higher than
  the extension's own.
- `max_version` is `(major, minor)`; a major the stream does not have
  raises `BufferError`, and the minor is not compared. `None` means the
  stream's version. Any other keyword raises
  `NotImplementedError`, and a closed stream raises `StreamClosedError`.
- `sharedbox::stream::from_capsule` checks the segment as `stream::open`
  does, so a box's handle gives `status::kind_mismatch`. The handle claims
  no sender and opens no reader.
- A consumer that takes the handle renames the capsule
  `"used_sharedbox_stream"` and destroys the stream it gets, which
  releases the handle. `release` behaves as a box handle's does.
- `sharedbox.SupportsSharedStream` is a `typing.Protocol` with
  `__sharedbox_stream__`.

## Rust crate (deferred)

A Rust crate is not part of this release. It will be a safe layer over
the headers through cxx, so Python, C++ and Rust share one
implementation of the protocols, with `schema_hash` and the default name
computed in Rust and checked against the test vector above.

## Build and packaging

- `include/sharedbox/core.hpp`, `box.hpp`, `stream.hpp`, `sharedbox.hpp`,
  `python.hpp`, `sharedbox_c.h` and `sharedbox_c.cpp` are in the repository; the build
  installs them into the wheel under `sharedbox/include/`, and
  `cmake/sharedbox-config.cmake` under `sharedbox/share/cmake/sharedbox/`,
  next to a
  `sharedbox-config-version.cmake` the build writes from the package
  version. Before 1.0 it accepts a request for the same minor version
  only (`SameMinorVersion`), from 1.0 on the same major version.
- CMake targets: `sharedbox::headers`, an interface target that requires
  `cxx_std_20` (and links `rt` and `Threads::Threads` on Linux, `bcrypt`
  on Windows), and
  `sharedbox::c`, which links `sharedbox::headers` and adds
  `sharedbox_c.cpp` to the sources of whatever links it. Both work through
  `FetchContent` and through `find_package(sharedbox)`. A project that
  links `sharedbox::c` without the CXX language enabled stops at configure
  time with a message saying so.
- A Python extension that uses the header adds `sharedbox` to its
  `[build-system] requires`, calls `sharedbox.get_include()` and builds as
  C++20. Built with scikit-build-core, it finds the CMake config through
  `find_package(sharedbox)` alone, since scikit-build-core searches the
  build environment's site-packages. The sharedbox extension itself builds as C++20.

## Out of scope

- Queues, which would get `__sharedbox_queue__`.
- C functions for streams. C++ code takes a stream from Python through
  `__sharedbox_stream__` or opens it by name; C code cannot use a stream.
- `Global\` names on Windows. They would let a service in session 0 share
  a box with a desktop application, but creating a file mapping there
  needs `SeCreateGlobalPrivilege` and a security descriptor that lets the
  other session's user open it.
- A vcpkg port and a headers-only wheel.
- macOS. Every platform detail lives in `core.hpp` and `box.hpp`, so macOS
  would be a third platform there. Known obstacles: POSIX shared memory names are
  limited to 31 characters, which `SBX:<name>` with names of up to 240
  characters does not fit; there is no futex; there is no
  `posix_fallocate`; leftover segments cannot be listed.
- A read-only open mode.
- Big-endian hosts.

## References

- Arrow PyCapsule Interface:
  https://arrow.apache.org/docs/format/CDataInterface/PyCapsuleInterface.html
- DLPack Python specification (`__dlpack__`, `max_version`, capsule
  renaming): https://dmlc.github.io/dlpack/latest/python_spec.html
- Ulrich Drepper, "Futexes Are Tricky":
  https://www.akkadia.org/drepper/futex.pdf
- psutil, process start time as identity:
  https://github.com/giampaolo/psutil
- Microsoft, kernel object namespaces (`Local\`, `Global\`):
  https://learn.microsoft.com/en-us/windows/win32/termserv/kernel-object-namespaces
