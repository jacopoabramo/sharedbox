---
icon: lucide/wrench
---

# How to generate a C and C++ header from your types

When your C or C++ code reads a [box](../explanation/glossary.md#box) or a
[stream](../explanation/glossary.md#stream), it has to know where each
[field](../explanation/glossary.md#field) sits in the record and what its
[schema hash](../explanation/glossary.md#schema-hash) is. You can copy those
numbers out of Python by hand, as
[How to accept a box in a C++ extension](accept-a-box-in-cpp.md) does, but
then they go stale as soon as the class changes. `python -m sharedbox.codegen`
writes them into a header for you: a struct per type, its schema hash
and field positions as constants, and checks that make your build fail when
the struct no longer matches the layout `sharedbox` computes. With CMake, the
function `sharedbox_generate_header` runs it at build time, so the header
follows every edit to your Python types.

## Before you start

!!! note "What you need"

    `sharedbox` installed in the Python that runs the generator, a C11
    compiler for C code or a C++20 compiler for C++ code, and CMake 3.30 or
    newer if you let CMake run the generator.

## Put the types in a module of their own

The generator imports the module that defines your types, and Python runs
your package's `__init__.py` before it. Both run at build time, before your
extension exists, so neither may import the extension. Keep the types in a
module that imports nothing more than `sharedbox` and the standard library,
and have `__init__.py` import the extension only when something first uses
it:

```python
# src/my_package/_types.py
from dataclasses import dataclass

from sharedbox import SharedBox


class Settings(SharedBox, identity="my-package/settings/1"):
    rate_hz: float = 1000.0
    """Samples per second."""
    count: int = 0


@dataclass(frozen=True)
class Sample:
    index: int
    value: float
```

Each type you pass to the generator is either a `SharedBox` subclass or a
type a stream can carry. An item type that has no class of its own, such as
`tuple[int, float]`, gets a name when you bind it to one at module level
(`Reading = tuple[int, float]`), and that name is what the header calls it.

## Generate the header with CMake

`find_package(sharedbox)` gives your CMake project the function
`sharedbox_generate_header`, which adds the header to a target you already
have:

```cmake
find_package(Python COMPONENTS Interpreter Development.Module REQUIRED)
find_package(sharedbox CONFIG REQUIRED)
nanobind_add_module(_producer STABLE_ABI FREE_THREADED src/my_package/_producer.cpp)
target_link_libraries(_producer PRIVATE sharedbox::headers)
sharedbox_generate_header(_producer
    HEADER my_package_types.h
    TYPES my_package._types:Settings my_package._types:Sample
    PYTHONPATH ${CMAKE_CURRENT_SOURCE_DIR}/src)
```

`TYPES` names each type as `module:attribute`. `PYTHONPATH` lets the
generator import your package from its source folder, because the package
is not installed yet while it builds. The function writes the header into
`sharedbox_generated/` in the build folder, adds that folder to the
target's include path and builds the header before the target. It runs the generator with `Python_EXECUTABLE`, so call
`find_package(Python)` first; configure stops with a message if you
don't. [Build against the header](accept-a-box-in-cpp.md#build-against-the-header)
says how CMake finds `sharedbox` in the first place.

The generator also writes a dependency file listing every module of your
package it imported. CMake reads it, so when you edit `_types.py` the next
build generates the header again, and a build that changes nothing leaves
the header alone.

## Generate the header without CMake

Any other build runs the same command itself, with your package importable:

```sh
python -m sharedbox.codegen my_package._types:Settings my_package._types:Sample \
    -o my_package_types.h --depfile my_package_types.h.d
```

`-o` names the header and `--depfile`, which is optional, names a
Make-style dependency file. If an argument names something the generator
cannot describe, such as a module that fails to import, an attribute that
is neither a box class nor an item type, or a field of a kind the generator
does not cover yet, the command prints a message naming the argument, or
the type and field, and exits with status 1. Under CMake that message
stops the build.

## Read the header

For the two types above the header holds one struct each, with the
members in the order of their stored offsets and each field's documentation
from Python as a comment:

```c
/* my_package._types.Settings */
struct settings {
    double rate_hz; /* offset 0; Samples per second. */
    int64_t count; /* offset 8 */
};

/* my_package._types.Sample */
struct sample {
    int64_t index; /* offset 0 */
    double value; /* offset 8 */
};

#define SETTINGS_SCHEMA_HASH UINT64_C(0x4895a50d4a575738)
#define SETTINGS_RECORD_SIZE 16
#define SETTINGS_FIELD_RATE_HZ 0
#define SETTINGS_FIELD_COUNT 1
#define SAMPLE_SCHEMA_HASH UINT64_C(0x0873a4b437aa146f)
```

Where `sharedbox` leaves a gap between two fields, the struct fills it with
a `uint8_t _padN[k]` member, so `sizeof(struct settings)` is the size of the
record. `sharedbox` puts every field at a multiple of its alignment, so the
compiler adds no padding of its own and every member is aligned for its
type: you can take a pointer to one. The header asserts every member's offset and every struct's size
with `_Static_assert`, or `static_assert` in C++, so if the struct ever
disagrees with `sharedbox`'s layout, your build fails with "layout changed"
before anything reads a wrong byte.

A struct member keeps the Python name unless that name is a C keyword, which
gets a `_` suffix (`int_`), or is not an ASCII identifier, which becomes the
field's position (`_1`); the comment beside the member gives the Python
name either way. The C++ part sits in a namespace named after the header
file, here `my_package_types`. Because a namespace and a struct cannot share
a name, the generator refuses a header named after one of its types, such
as `settings.h` for `Settings`. It also refuses two Python names that would
become one C name, such as the fields `int` and `int_`, which both become
the member `int_`, or `v` and `V`, which both become the constant
`SETTINGS_FIELD_V`; the message names both, and renaming one fixes it.

## Use it from C++

In C++, `check` tells you whether a box or stream holds the type laid out
the way the header has it. It compares the schema hash and then every
field's kind, offset, size and alignment, so it returns `false` for a box
that another program laid out differently under the same hash. After it
passes, `read` copies the whole record into the struct and `write`
writes it back:

```cpp
#include <sharedbox/python.hpp>
#include "my_package_types.h"
namespace types = my_package_types;

auto box = sharedbox::python::take_box(obj.ptr(), SETTINGS_SCHEMA_HASH);
if (!box)
    throw nb::python_error();
if (!types::check<settings>(*box))
    throw nb::type_error("Settings is laid out differently");

auto value = types::read<settings>(*box);
double rate = value->rate_hz;
value->count += 1;
types::write(*box, *value);
```

For a stream, `types::check<sample>(stream)` does the same against the
stream's item type, and the struct is the item you send:

```cpp
sample item{i, i * 0.5};
sender.send(std::as_bytes(std::span{&item, 1}), sharedbox::seconds(1.0));
```

## Use it from C

C code gets the structs and constants and, for each type,
`<type>_validate`. It returns 0, or the position, counting from 1, of the
first member whose value `sharedbox` would refuse to read, such as a `bool`
member that holds 2. Call it before you write a struct you filled in C, and
after you copy one out of a segment:

```c
#include "my_package_types.h"

struct settings value = {1000.0, 0};
int bad = settings_validate(&value);  /* 0: every member is valid */
```

Copy a field with `sbx_read` and `sbx_write` from
[How to accept a box in a C extension](accept-a-box-in-c.md), using
`SETTINGS_FIELD_COUNT` as its index instead of a number you wrote by hand.

## Kinds the header covers

The header covers fields and items of fixed size: `bool`, `int`, `float`,
`complex`, the `numpy` numbers and `datetime64`, records, tuples and arrays
of a fixed shape, and records and tuples nested in each other. For any other
kind, such as a `str` or a list, the generator stops with a message naming
the type and the field.

## Next steps

- [How to accept a box in a C++ extension](accept-a-box-in-cpp.md): taking
  a box from Python and what the header library does with it
- [Segment layout](../reference/segment-layout.md): the bytes of every kind
