---
icon: lucide/compass
---

# How-to Guides

Each guide walks you through one task. Pick the one that matches what
you're trying to do; if `sharedbox` is new to you, the
[tutorials](../tutorials/index.md) are a better place to start.

### Install

- [How to install sharedbox](install-sharedbox.md): the wheels, the
  platforms and the `benchmarks` extra
- [How to migrate from 0.7](migrate-from-0.7.md): the changes code written
  for 0.7 needs
- [How to migrate from 0.9](migrate-from-0.9.md): the changes code written
  for 0.9 needs
- [How to migrate from 0.12](migrate-from-0.12.md): why 0.12 and the next
  release cannot share boxes, and the C++ names that change

### Use a box or a stream

Name, fill, share and remove a [box](../explanation/glossary.md#box), or send
items through a [stream](../explanation/glossary.md#stream).

- [How to name a box](name-a-box.md): let the class name it, or choose the
  name
- [How to store text and bytes](store-text-and-bytes.md): pick a
  capacity and handle values that do not fit
- [How to store records](store-records.md): dataclasses, named tuples and
  typed dicts as one field
- [How to store a value with its time](store-a-value-with-its-time.md):
  a timestamp the write takes, or one you already have
- [How to store lists, sets and dicts](store-collections.md): collections
  with a capacity in elements
- [How to store arrays](store-arrays.md): a shape, a dtype and any DLPack
  library
- [How to store numpy numbers](store-numpy-numbers.md): numpy scalars in
  number fields, and fields of numpy's fixed-width types
- [How to set defaults and check values](set-defaults-and-check-values.md):
  defaults, keyword-only fields and `__post_init__`
- [How to change several fields at once](change-several-fields-at-once.md):
  write with `update` and read with `snapshot`
- [How to change a field from several processes](change-a-field-from-several-processes.md):
  read and write under one lock with `locked`, so no update is lost
- [How to send a box to another process](send-a-box-to-another-process.md):
  as an argument, by name, or to a pool
- [How to request work from the process that owns a box](request-work-from-the-owner.md):
  attributes the owner publishes, requests it answers, and what happens
  when one fails
- [How to clean up segments](clean-up-segments.md): close, unlink, and
  recover after a crash
- [How to follow a whole reference graph](follow-a-whole-reference-graph.md):
  one callback for changes in every box a box refers to
- [How to send items through a stream](send-items-through-a-stream.md): one
  sender, readers that receive every item or only the newest, and asyncio
- [How to attach metadata to a box or stream](attach-metadata.md): units or
  calibration that every process reads, and the version each item was sent
  under
- [How to send bluesky documents to another process](send-bluesky-documents-to-another-process.md):
  a `RunEngine` sends, other processes receive every event or only some

### C and C++

Read and write a box from compiled code, with or without Python.

- [How to accept a box in a C++ extension](accept-a-box-in-cpp.md): take
  the box a Python caller passes, through `sharedbox.hpp`
- [How to accept a box in a C extension](accept-a-box-in-c.md): the same
  through `sharedbox_c.h`
- [How to open a box from a program](open-a-box-from-a-program.md): open
  a box by name from a program with no Python

### Measure

- [How to run the benchmarks](run-benchmarks.md): time sharedbox on your
  own machine with `benchbox`

To change `sharedbox` itself, see [Contributing](contribute.md).
