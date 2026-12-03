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
`sharedbox_generated/` in the build folder and builds it before the target.
It puts two folders on the target's include path: that one and
`sharedbox`'s own include folder. Every generated header includes
`sharedbox/codegen.h`, so even a C target that doesn't link
`sharedbox::headers` finds it. The function runs the generator with
`Python_EXECUTABLE`, so call `find_package(Python)` first; configure stops
with a message if you don't.
[Build against the header](accept-a-box-in-cpp.md#build-against-the-header)
says how CMake finds `sharedbox` in the first place.

The generator also writes a dependency file naming the `.py` file of every
module that can change the header: the modules of your types' top-level
packages, the module of every box class you pass and of its base classes,
the module of every record or enum class a type holds and of its base
classes, the class of an enum value in a `Literal` included, and the modules
of `sharedbox.codegen` itself. It leaves out the classes of `sharedbox` and
of the standard library. CMake reads the file, so when you edit `_types.py`,
edit a box, record or enum in another package, or upgrade `sharedbox`, the
next build generates the header again. A build that changes
nothing leaves the header alone.

## Generate the header without CMake

Any other build runs the same command itself, with your package importable:

```sh
python -m sharedbox.codegen my_package._types:Settings my_package._types:Sample \
    -o my_package_types.h --depfile my_package_types.h.d
```

`-o` names the header and `--depfile`, which is optional, names a
Make-style dependency file. The header includes `sharedbox/codegen.h`, so
your compiler needs the folder that `sharedbox.get_include()` returns on its
include path. If an argument names something the generator
cannot describe, such as a module that fails to import, an attribute that
is neither a box class nor an item type, or a field of a kind the generator
does not cover yet, the command prints a message naming the argument, or
the type and field, and exits with status 1. Under CMake that message
stops the build.

## Read the header

For the two types above the header holds one struct each, with the
members in the order the class declares them and each field's documentation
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

`sharedbox` places each field at the first multiple of its alignment after
the field before it, which is where a C compiler puts the member, so every
member is aligned for its type and you can take a pointer to one. The
struct gets a `uint8_t _padN[k]` member only where `sharedbox` leaves more
room than the compiler would: before an array, which `sharedbox` stores at a
multiple of 64, and after the last field, up to the size of the record. So
`sizeof(struct settings)` is the size of the record. The header asserts every member's
offset and every struct's size and alignment with `_Static_assert`, or
`static_assert` in C++, so if the struct ever disagrees with `sharedbox`'s
layout, your build fails with "layout changed" before anything reads a wrong
byte.

A struct member keeps the Python name unless that name is a C keyword, which
gets a `_` suffix (`int_`), or is not an ASCII identifier, which becomes the
field's position (`_1`); the comment beside the member gives the Python
name either way. Some names that the Windows or X11 headers define as
macros, such as `ERROR`, `DELETE`, `NULL` or `near`, get the suffix too
(`ERROR_`), because the macro would replace the name wherever one of those
headers is included, and the C++ part of the header includes `windows.h` on
Windows.

In C++ the structs, their asserts, `validate` and the functions that
[Use it from C++](#use-it-from-c) describes sit in a namespace named after
the header file, here `my_package_types`, so you write
`my_package_types::settings`. C has no namespaces, so the same names are
global there. The macros are global in both languages.

Some names would break the header or the code that uses it, so the
generator refuses them with a message. The namespace can't take the name of
anything the header declares in it, because after `using namespace` that
name would be ambiguous. So it refuses a header named after a struct, an
enum, a `validate` function, the `_invalid` function that checks the
elements of a collection, a function that changes a set or dict, or the C++
function of a member, such as `settings.h` or `settings_validate.h` for
`Settings`, or `add_ids.h` and `ids.h` next to a set `ids`. It also refuses
a header named after a C++ function every header declares, such as
`update.h` or `check.h`. Nor can the namespace take a name the C++ part uses
at global scope, because it would clash with that name or put the header's
names inside it, so `sharedbox.h`, `std.h` and a header named after a name
of `sharedbox/codegen.h`, such as `sbx_bool.h`, are refused too.

The generator also refuses two arguments whose structs would take one name,
and two Python names that would become one C name, such as the fields `int`
and `int_`, which both become the member `int_`, or `v` and `V`, which both
become the constant `SETTINGS_FIELD_V`. The message names both, and renaming
one fixes it. A type named like a C++ function of the header, such as
`Update` or `Check`, or `AddIds` next to a set `ids`, isn't refused: its
struct takes the next free name, `update_2`, `check_2` or `add_ids_2`, and
its macros take that name too, as in `UPDATE_2_SCHEMA_HASH`.

## Member types

A plain integer type would misdescribe the bytes of some kinds, so the
header declares a member of those kinds with a type from
`sharedbox/codegen.h`, which every generated header includes:

| Type | Stored as |
| --- | --- |
| `sbx_bool` | one byte, 0 or 1, for a `bool` |
| `sbx_float16` | the bits of an IEEE binary16 number, in a `uint16_t` |
| `sbx_bfloat16` | the bits of a bfloat16 number, in a `uint16_t` |
| `sbx_datetime64` | an `int64_t` count of nanoseconds since 1970-01-01 UTC; `SBX_NAT` is the value of a not-a-time |

`sbx_bool` is the one that differs between the languages. In C it is a
`uint8_t`, so the compiler accepts any integer and `validate` catches a byte
other than 0 or 1. In C++ it is `sharedbox::boolean`, a one-byte type that
you set from a `bool` and read as one, so for a field `armed` the assignment
`value.armed = 7` doesn't compile.

The header doesn't use `bool` or `_Bool` for a stored boolean because an
object of those types that holds a byte other than 0 or 1 is undefined
behaviour. The compiler may assume such a byte away, and then `validate`
couldn't see the 2 that `sharedbox` refuses to read. For the same reason
`validate` reads the byte as a `uint8_t`, not through `operator bool`, which
would turn a stored 2 into 1.

## Use it from C++

In C++, `check` tells you whether a box or stream holds the type laid out
the way the header has it. It compares the schema hash and then every
field's kind, offset, size and alignment, so it returns `false` for a box
that another program laid out differently under the same hash. After it
passes, `read` copies the whole record into a struct and `write` stores a
whole struct in the box:

```cpp
#include <sharedbox/python.hpp>
#include "my_package_types.h"
namespace types = my_package_types;

auto box = sharedbox::python::take_box(obj.ptr(), SETTINGS_SCHEMA_HASH);
if (!box)
    throw nb::python_error();
if (!types::check<types::settings>(*box))
    throw nb::type_error("Settings is laid out differently");

auto value = types::read<types::settings>(*box);
double rate = value->rate_hz;

types::settings fresh{2000.0, 0};
types::write(*box, fresh);
```

`write` stores the whole struct and counts a write on every field, so a
watcher of any field wakes up. Between your `read` and your `write`, another
process can write a field too, and `write` then puts your old bytes back.
When the new value depends on the old one, or other processes write other
fields of the same box, use `update`. It takes the write lock, copies the
record into a struct, calls your function on it, stores the fields and
releases the lock, so no other process writes in between. It counts a write
only on the fields whose bytes changed, and it returns the stored struct:

```cpp
auto stored = types::update<types::settings>(*box, [](types::settings &value) {
    value.count += 1;
});
if (!stored)
    throw std::runtime_error("update failed");
```

`update` waits up to five seconds for the lock, or the `sharedbox::seconds`
you pass as a third argument, and returns an error if it can't take it. If
your function throws, the exception reaches you after `update` has released
the lock, and the record is as it was. Keep `read` for when you only look at
the record, and `write` for when you replace all of it whatever it held.

`read` returns the record by value and `update` keeps two copies of it on
the stack, so a record of hundreds of KiB can overflow the stack of the
thread that calls them; a Windows main thread has 1 MiB.

For a stream, `types::check<types::sample>(stream)` does the same against
the stream's item type, and the struct is the item you send:

```cpp
types::sample item{i, i * 0.5};
sender.send(std::as_bytes(std::span{&item, 1}), sharedbox::seconds(1.0));
```

Brace initialisation fills the members in the order the Python class
declares them. A padding member before an array takes an initialiser of its
own, though, so assign the members of a struct that holds an array one by
one.

## Use it from C

C code gets the structs and constants and, for each type,
`<type>_validate`. It returns 0, or the position, counting from 1, of the
first member whose value `sharedbox` would refuse to read or would read
differently, such as an `sbx_bool` member that holds 2 or a `str` that isn't
UTF-8. Call it before you write a struct you filled in C, and after you copy
one out of a segment. C++ code finds the same function in the namespace, as
`types::settings_validate`:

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
of a fixed shape, and records and tuples nested in each other.

It also covers `str` and `bytes`. Each becomes two members: a
`uint32_t` named `<member>_len` that holds the length in bytes, then a
`char` array as long as the capacity, of which only the first `_len` bytes
are in use. In C++, a function named after the member returns a
`std::string_view` over those bytes, cut at the capacity if `_len` is
larger. `write` and `update` refuse a field whose length is above its
capacity, with `status::range`. A stream item that is a `str` or `bytes` on
its own is refused, because a struct of its two members can be rounded past
the stored size; put it in a record instead.

`date`, `time`, `datetime`, `timedelta` and `UUID` members hold the bytes
the [segment layout](../reference/segment-layout.md) gives them, and
`SBX_TIME_NAIVE` and `SBX_TIME_FOLD` from `sharedbox/codegen.h` name the
bits of a time's `flags`. `<type>_validate` checks each length against its
capacity, each `str` for UTF-8, and each date, time and duration against the
range Python accepts.

The UTF-8 check is there because Python reads bytes that aren't UTF-8 as
replacement characters and reports no error, so a C program that wrote them
would otherwise go unnoticed. It is the function
`sbx_utf8_valid(bytes, length)` from `sharedbox/codegen.h`, which you can
call on any bytes. It accepts strict UTF-8 only: no overlong forms, no
surrogates, nothing above U+10FFFF and no sequence cut short by the end.

It also covers enums, flags, `Literal` types, optionals and unions. An enum
or a `Literal` is stored as the `uint16_t` position of its value, and the
header gives that position a type of its own. In C++ the type is an
`enum class` of `std::uint16_t`, so `value.color = 1` does not compile and
you write `value.color = types::Color::BLUE`. C cannot fix the size of an
enum before C23, so there the type is a `uint16_t` with the same name and
the header defines a constant for each member, such as `COLOR_BLUE`. An enum
takes its class's name. A `Literal` takes the name of its struct and field,
such as `choices_mode`, and its enumerators are named after its values, or
after their positions (`_1`) where a value is not an identifier or repeats
another. If another value is already named `_1`, the position name becomes
`_1_1`. An enumerator follows the naming rule for struct members above, so the
member `ERROR` of a class `Status` is `ERROR_` in C++. Its C constant keeps the
name, `STATUS_ERROR`, because the class's name comes first. A comment
beside each enumerator gives the Python value. The header defines each type
once, before the first struct that uses it.

The position is not the Python value, so an `Enum` whose members are 10, 20
and 30 is still 0, 1 and 2 in the header. That is safe for an `Enum` or a
`StrEnum`, because their members are not integers in Python. An `IntEnum`, a
class that mixes `int` into `Enum` and a `Literal` of only integers (`bool`
included) are integers, so a C++ cast to an integer must give the number
that `int()` gives in Python. The generator therefore accepts them only when
their values are 0, 1, 2 and so on in order, and otherwise refuses the type
with a message that names the values it found. An `IntEnum` numbered with
`auto()` counts from 1, which the message says; give the class a
`_generate_next_value_` that returns `count`, or declare it as an `Enum`.
The generator also refuses an enum whose type name is the name of the member
that holds it, such as a class `mode` on a field `mode`, because C++ rejects
that declaration. A union names each member after its type in snake case, so a
union of `Color` has the member `color`, and a union of an enum class named
`color` is refused for the same reason as the field `mode` above. A record
named `color` is accepted, because its member is declared as
`struct color color;`.

A flag is stored as its `uint64_t` bits, with a constant for each member,
including a member of several bits (`ADMIN = 12` gives a constant of `0xc`).
`<type>_validate` refuses every bit that no member declares, whatever the
class's boundary, `enum.IntFlag` included. The generator refuses a flag with a
member whose value is negative or above 2**64 - 1, because a constant of the
header cannot hold it.

An optional or a union gets a struct of its own that holds a `present` byte or
a `tag`, then the value: `data` in an optional, and in a union one member per
Python type, named after that type with underscores between its words
(`Point` gives `point` and `MyPoint` gives `my_point`), with a tag constant
for each. A value that takes two C members, such as a `str` in an optional or a
union, is a struct of its own holding `data_len` and `data`. A union's `str`
member reads as `<field>.str.data_len` and `<field>.str.data`, and an
optional's as `<field>.data.data_len` and `<field>.data.data`. In C++, the
optional's `value()` and the union's `as_<type>()`, such as `as_my_point()`,
return a pointer to the value, or `nullptr` when the presence byte or the tag
selects something else, so `value()->data_len` is the length of an optional
`str`.

A view of a member inside an optional or a union is named after the field and,
in a union, the member, such as `note(v)` or `word_str(v)`. It returns a
`std::optional` of the view, which is empty when the member is not selected.

It also covers `BoundedList`, `BoundedSet` and `BoundedDict`, declared as
`Annotated[BoundedList[T], Capacity(n)]`. Each becomes a struct of its
`length` and `items[n]`. In a list or set each item is the element itself, as
in `int16_t items[3]`. An element that takes two C members, as a `str` or
`bytes` does with its length and its characters, sits instead in an item
struct padded to the size of one slot, which holds it as `value`
(`items[i].value_len`); a dict's item is such a struct too, holding `key`
and `value`. `validate` checks each `length` against the capacity and the
rules of each element in use. A C writer of a set or dict also sets to zero
every byte of a used slot that the element or item does not fill, such as
padding, and stores each element or key only once, because `validate` checks
neither. Python finds an element or key by comparing whole slots, so it does
not find one stored with nonzero padding. The functions further down do both
for you in C++, and so do the `sbx_set_*` and `sbx_dict_*` calls in C, which
[How to accept a box in a C extension](accept-a-box-in-c.md) describes.

The generator refuses a plain `list`, `set`, `frozenset`, `dict` or
`tuple[T, ...]` with a `Capacity`, and its message names the bounded class to
declare instead. It also refuses an element, key or value that holds another
collection at any depth, such as a record with a list member.

In C++, a function named after the field returns a `std::span` over the
items in use, so a loop over it never reads past `length`, nor past the
capacity when a value is broken:

```cpp
for (const auto &item : types::marks(*value))
    use(item.key, item.value);
```

`write` sends only the bytes in use of these fields, as a box write of them
requires.

To change a set or dict from C++, call the functions the generator writes
for it instead of setting the bytes yourself. Take a class `Tags` with a set
`ids` and a dict `marks`. The set gets `add_ids`, `contains_ids` and
`erase_ids`, and the dict gets `put_marks`, `find_marks` and `erase_marks`.
They store an element or key the way Python does, with zero padding, `-0.0`
as `0.0` and the fold bit of a naive time cleared, and they keep an equal one
only once. Each takes the box first, or the stream for a stream item, from
which it reads the type of the field. The struct comes next, then the
element, or the key and the value. They work on the struct you pass, so you
call them inside `update`, which stores what they changed:

```cpp
auto stored = types::update<types::tags>(*box, [&](types::tags &value) {
    if (!types::add_ids(*box, value, 3) || !types::put_marks(*box, value, 12, true))
        throw std::runtime_error("tags not changed");
});
```

Each function returns a `sharedbox::result`, and a call that fails changes
nothing. The example throws when a call fails, so `update` leaves the
record as it was; calling `value()` on a failed result would end the program
instead. `add_ids` gives `true` when it stored the element and `false` when
an equal one was there. `erase_ids` and `erase_marks` give `true` when they removed one, and
`contains_ids` says whether one is stored. `find_marks` gives the index of
the key's item in `marks(value)`, or an empty `std::optional` when no key
matches, and `put_marks` replaces the value of an equal key.

An add or a put gives `status::range` when the set or dict is full and the
element or key is new, and when Python would refuse a value, such as a NaN or
an aware time. The other functions report such a value as not stored. A `str`
or `bytes` element, key or value is passed as a `std::string_view`, and one
longer than its capacity counts as refused.

A set inside a record, optional, union or `Timed` takes its name from the
members that lead to it, joined with underscores, as `add_bin_ids` does for
the set `ids` of a record `bin`. When an optional or a union does not select
the member that holds the set, the functions give `status::range`.

A `Timed[T]` becomes a struct of `value` and `timestamp_ns`, with the
timestamp at or after the end of the value. `validate` applies the
rules of the value. A `write` that stores `SBX_TIMED_MARK`, from
`sharedbox/codegen.h`, as a timestamp stores the time of the write instead,
as `Timed.now` does in Python.

For any other kind, such as a `Decimal` or an array declared with a
`MaxShape`, the generator stops with a message naming the type and the field.

## Next steps

- [How to accept a box in a C++ extension](accept-a-box-in-cpp.md): taking
  a box from Python and what the header library does with it
- [Segment layout](../reference/segment-layout.md): the bytes of every kind
