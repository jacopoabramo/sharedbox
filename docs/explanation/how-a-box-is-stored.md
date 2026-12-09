---
icon: lucide/lightbulb
---

# How a box is stored

When you write `mailbox.letters = 2`, the number has to end up somewhere
every process can see, in a form every process understands. This page
explains where a [box](glossary.md#box) lives in memory, how its values are
stored, and how two processes make sure they agree on what the bytes mean.
[Segment layout](../reference/segment-layout.md) has every offset and step
in full.

## One named mapping per box

Every box lives in one block of memory that the operating system lets
several processes map at the same time, its
[segment](glossary.md#segment). The block has a name, so any process that
knows the name can open it, which is how a second process finds your
box.[^shm-open]

On Linux it is a POSIX shared memory object, `/dev/shm/SBX:<name>`,
created with mode `0600`, readable and writable by its owner
only.[^shm-open] On Windows it is a file mapping backed by the page file,
`Local\SBX:<name>`, which Windows deletes when the last process closes
it.[^create-file-mapping] The standard library's
`multiprocessing.shared_memory` creates the same kind of object on
Windows.[^shared-memory] Creation always asks for a new name, so a box
never attaches to a block that another program created first.
[Names](../reference/segment-layout.md#names) lists every object name.

## A fixed layout: header, field table, record

Inside the block, everything has a fixed place. Here is the memory of the
tutorial's `Mailbox` box, with its `int`, its `bool` and its 32-byte `str`,
after the second process set `letters` to 2. The left column is the
address, the right one what is stored there; point at a part to read more:

```d2 title="The memory of a Mailbox box"
...@diagrams/style
grid-columns: 1
vertical-gap: 0
header: "header  0x000 - 0x07F" {
  shape: sql_table
  tooltip: The first line, up to 0x03F, has the same fields in every kind of segment and is written once when the box is created. The second line, from 0x040, starts with the words that writes and waits change, then holds the box's geometry.
  "0x000": "magic  \"SBX_BOX_\", written last"
  "0x008": "format version 2.0"
  "0x010": "schema_hash"
  "0x018": "create_id"
  "0x020": "creator start and pid namespace"
  "0x030": "creator pid, waiter_slots  64"
  "0x038": "size  0x1000"
  "0x040": "seq  2, even: no write running"
  "0x048": "writer_pid  0"
  "0x04C": "wake_word"
  "0x050": "reserved  0"
  "0x054": "sleepers  0"
  "0x058": "field_count  3"
  "0x05C": "record_size  48"
  "0x060": "record  0x980"
  "0x064": "reserved  0"
  "0x068": "types_size  0, then reserved"
}
fields: "field table  0x080 - 0x0AF" {
  shape: sql_table
  tooltip: One 16-byte entry per field in declaration order. Each gives the offset in the record, the size the value takes, the kind code, the alignment and, for a str, bytes or decimal, the capacity. A process that opens the box copies this table once.
  "0x080": "letters  +0x00, int, 8"
  "0x090": "flag_up  +0x08, bool, 1"
  "0x0A0": "owner  +0x0C, str, 36, capacity 32"
}
counts: "write counts  0x0B0 - 0x17F" {
  shape: sql_table
  tooltip: One u64 per field, raised by every write to it, so a watcher can tell which fields changed. Each count has a 64-byte line to itself.
  "0x0B0": "padding to a 64-byte boundary"
  "0x0C0": "letters  1, then unused"
  "0x100": "flag_up  0, then unused"
  "0x140": "owner  0, then unused"
}
slots: "waiter slots  0x180 - 0x97F" {
  shape: sql_table
  tooltip: 64 slots of 32 bytes, one per thread waiting for changes. Each records an owner word with the owner's pid, the count of the slot's claims and the slot's state, then the owner's start time and pid namespace, which count its current wait added 1 to, and an interrupt flag.
  "0x180": "slot 0  owner, start, pidns, asleep_on, interrupt"
  "0x1A0": "slot 1"
  "...": "slots 2 to 63"
}
record: "record  0x980 - 0x9AF" {
  shape: sql_table
  tooltip: The field values in the order the class declares them, each at a multiple of its alignment. Every value is little-endian.
  "0x980": "letters = 2 | 02 00 00 00 00 00 00 00"
  "0x988": "flag_up = False | 00"
  "0x989": "padding to a multiple of 4"
  "0x98C": "owner length = 3 | 03 00 00 00"
  "0x990": "owner = \"Ada\" | 41 64 61, then unused"
}
rest: "unused  0x9B0 - 0xFFF" {
  shape: sql_table
  tooltip: The mapping is rounded up to whole 4 KiB pages.
  "0x9B0": "rest of the first 4 KiB page"
}
```

[Layout](../reference/segment-layout.md#layout) gives every offset. The
values you pass to [`create`][sharedbox.SharedBox.create] are in the record
before the header's `magic` word is set, and a process that attaches waits
for that word, so it never sees a [field](glossary.md#field) before it
holds its starting value.

Fixed places might look rigid next to something like a dictionary kept in
shared memory, but they buy three things:

- Reading or writing a field is one copy of a known number of bytes to or
  from a known address. There is no structure to walk and nothing to
  rebalance.
- Values are stored as plain bytes that the native module converts. Nothing
  is ever unpickled. Unpickling runs code chosen by whoever wrote the
  bytes,[^pickle] so a box whose values were pickles would let any process
  that can write the block run code in every process that reads it.
- A process that opens the block with a different version of the class is
  refused: the [schema hash](glossary.md#schema-hash) in the header must
  match the hash the opener computes from its own class.

The record's position is stored as a distance from the start of the block,
not as an address, because each process maps the block at a different
address.

## How values are stored

Every value is turned into a fixed number of bytes: numbers packed the way
`struct` packs them, text as UTF-8. Reading turns the bytes back into a
value, and nothing stored is ever unpickled or run as code.
The table in [`SharedBox`][sharedbox.SharedBox] lists the stored size of
each field type, and [Layout](../reference/segment-layout.md#layout) the
bytes of each kind.

Because each value is copied into the record as bytes, a box can only hold
the types it knows how to store, listed in [Field types](field-types.md),
and not any Python object.
A field takes the room of its [capacity](glossary.md#capacity) whatever it
holds. A `str`, `bytes` or `Decimal` field takes its 4-byte length and its
capacity, rounded up to a multiple of 4, so the record has the layout a C
compiler gives the same struct. The capacity still sets how long a value may
be.
[`Capacity`][sharedbox.Capacity] goes inside `Annotated` because it belongs
to the stored type, not to the field's options.

Each field is an attribute of the class, and reading or writing that
attribute is what reaches into the record. A plain class attribute with the
same name in a subclass would hide it, so a subclass can't simply assign a
new default to an inherited field; it declares the field again with an
annotation instead (see [`field`][sharedbox.field]).

Two box objects on the same segment share one record, so they always hold
the same values, and comparing them by value would tell you nothing. So `==`
on two boxes is `True` only when both are the same Python object, just as
`is` would be.

## The schema hash

Imagine one process declares the field at offset 16 as a `float` and
another, running older code, as an `int`. The second would read the first
one's numbers as nonsense, with no error to warn it. The field table can't
catch that: it gives each field's offset, capacity and kind, but not which
field is called `letters`, and only the classes know what the fields
mean. So when a process opens a block, something has to confirm that its
class agrees with the creator's about every byte.

That something is the [schema hash](glossary.md#schema-hash): a fingerprint
of the class's [identity](glossary.md#identity) and each field's name and
type, stored in the header by the process that creates the box.
[Schema identity](../reference/segment-layout.md#schema-identity) has the
exact text that is hashed and a worked example. A process that attaches
works out the hash from its own class and compares it with the header's
before it reads any field.

So anything that changes the meaning of the bytes changes the hash, and
[`attach`][sharedbox.SharedBox.attach] raises
[`SchemaMismatchError`][sharedbox.SchemaMismatchError] instead of reading
nonsense. That covers adding, removing, renaming or reordering a field,
changing its type or capacity, and changing the identity (which by default
happens when you move or rename the class). Changes that leave the bytes'
meaning alone don't affect it: a new method, a docstring, a different
default value.

It helps to know what the schema hash doesn't do:

- It is not a check of who created the block. Any process that can write
  the block can write any hash into the header. It protects against
  mistakes, such as an old and a new version of a program running at the
  same time, not against a hostile process. [Reading and
  writing](reading-and-writing.md#never-trust-the-shared-copy-of-the-layout)
  and the `0600` permissions deal with that.
- It does not cover changes in how sharedbox itself lays out a record
  between releases. The format version in the
  header does.
- 8 bytes of SHA-256 give 2^64 possible values, so two different classes
  sharing a hash by accident is not a practical concern.

## Sources

[^shm-open]:
    Linux manual page `shm_open(3)`: named shared memory, the name as the
    way to open it, permission bits.
    <https://man7.org/linux/man-pages/man3/shm_open.3.html>

[^create-file-mapping]:
    Microsoft, `CreateFileMappingW`: a mapping backed by the paging file,
    freed when its last handle is closed.
    <https://learn.microsoft.com/en-us/windows/win32/api/winbase/nf-winbase-createfilemappingw>

[^shared-memory]:
    CPython source, `Lib/multiprocessing/shared_memory.py` (the Windows
    branch uses a page-file-backed file mapping), and the documentation of
    `SharedMemory.close()` and `unlink()`.
    <https://github.com/python/cpython/blob/main/Lib/multiprocessing/shared_memory.py>,
    <https://docs.python.org/3/library/multiprocessing.shared_memory.html>

[^pickle]:
    Python documentation, `pickle`, the warning at the top of the page:
    unpickling can execute arbitrary code.
    <https://docs.python.org/3/library/pickle.html>
