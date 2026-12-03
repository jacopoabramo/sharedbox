---
icon: lucide/wrench
---

# How to accept a box in a C extension

A C extension can take a [box](../explanation/glossary.md#box) from Python just as a C++ one
does, through the C interface `sharedbox/sharedbox_c.h`. Most of the work is
the same, so this guide only shows what differs from
[How to accept a box in a C++ extension](accept-a-box-in-cpp.md). It uses
the same `Parcel` class and constants as
[that guide](accept-a-box-in-cpp.md#know-the-box-you-expect).

## Before you start

!!! note "What you need"

    A C compiler and a C++20 compiler on Windows or Linux. You need both
    because the C interface is itself written in C++;
    [Build against the header](accept-a-box-in-cpp.md#build-against-the-header)
    explains how it gets compiled into your extension.

## Build against the header

Follow [Build against the header](accept-a-box-in-cpp.md#build-against-the-header)
in the C++ guide, and with CMake link `sharedbox::c` instead of
`sharedbox::headers`.

## Take the box from the capsule

In C, `sbx_import` moves the capsule's [handle](../explanation/glossary.md#handle) into a
variable of your own, here `own`, and `sbx_release` lets go of it when
you're done:

```c
#include <Python.h>
#include <sharedbox/sharedbox_c.h>

#define PARCEL_SCHEMA UINT64_C(0x223e63b5a4e2ee25)

static PyObject *run(PyObject *self, PyObject *parcel) {
    PyObject *capsule = PyObject_CallMethod(parcel, "__sharedbox_box__", NULL);
    if (capsule == NULL)
        return NULL;
    sbx_handle *given = PyCapsule_GetPointer(capsule, "sharedbox_box");
    if (given == NULL) {
        Py_DECREF(capsule);
        return NULL;
    }
    sbx_handle own;
    int rc = sbx_import(given, &own);
    if (rc == SBX_OK)
        PyCapsule_SetName(capsule, "used_sharedbox_box");
    Py_DECREF(capsule);
    if (rc != SBX_OK)
        return PyErr_Format(PyExc_ValueError, "not a box sharedbox_c.h can open: %d", rc);
    if (sbx_schema_hash(&own) != PARCEL_SCHEMA) {
        sbx_release(&own);
        return PyErr_Format(PyExc_TypeError, "expected a Parcel box");
    }
    int64_t count = 0;
    rc = sbx_read(&own, 1, &count, sizeof count, NULL, NULL);
    sbx_release(&own);
    if (rc != SBX_OK)
        return PyErr_Format(PyExc_RuntimeError, "read failed: %d", rc);
    return PyLong_FromLongLong(count);
}
```

## Change a set or a dict

A set or dict field needs more than an `sbx_write` of new bytes, because
Python finds an element by comparing whole slots, so each element must be
stored in one form: padding zero, `-0.0` as `0.0` and the fold bit of a naive
time cleared. Six calls do that for a set or dict at the top level of a box:
`sbx_set_add`, `sbx_set_contains` and `sbx_set_erase`, and `sbx_dict_put`,
`sbx_dict_find` and `sbx_dict_erase`. They work on bytes you hold and never
touch the box, so you read the field with `sbx_read`, call one on that copy
and write the result back with `sbx_write`. Here a `BoundedSet[np.int8]` with
`Capacity(4)` is field 2, and the code adds 3 to it:

```c
uint8_t bytes[8];
size_t size = 0;
int8_t element = 3;
int added = 0;
int rc = sbx_read(&own, 2, bytes, sizeof bytes, &size, NULL);
if (rc == SBX_OK)
    rc = sbx_set_add(&own, 2, bytes, size, &element, &added);
if (rc == SBX_OK) {
    uint32_t length;
    memcpy(&length, bytes, sizeof length);
    sbx_value value = {2, bytes, 4 + length};
    rc = sbx_write(&own, &value, 1, 1.0);
}
```

`sbx_read` gives the length and every slot, so `bytes` holds the whole
capacity, 4 bytes of length and 4 of slots. `sbx_write` takes only the length
and the slots in use, which is why `value` is `4 + length` bytes long. `added`
is 1 when the call stored the element and 0 when an equal one was there.

`sbx_set_contains` and `sbx_dict_find` set `*found` instead, and
`sbx_dict_find` also gives the index of the key's slot when you pass a
pointer for it. `sbx_set_erase` and `sbx_dict_erase` set `*erased`, and
`sbx_dict_put` takes a key and a value and replaces the value of an equal
key. A call returns `SBX_E_RANGE` for a field of another kind, a size that is
not the field's, a null pointer, a new element or key when the set or dict is
full, and an element, key or value that Python refuses, such as a NaN or an
aware time. The calls that only look or remove report that element as not
found. `SBX_E_CORRUPT` means the length is above the capacity.

!!! warning "Another process can write between your read and your write"

    `sbx_write` replaces the bytes you give it, so a change another process
    makes between your `sbx_read` and your `sbx_write` is lost, and the C
    interface has no call that holds the write lock across both. If other
    processes write the field, change it from C++ with the generated `update`
    function, as [How to generate a C and C++ header from your
    types](generate-a-header-for-cpp.md) shows.

## What the C interface leaves out

`sharedbox_c.h` covers reading and writing, and little else. It opens or
imports a box (`sbx_open`, `sbx_import`), checks its schema hash
(`sbx_schema_hash`), reads and writes a field's bytes (`sbx_read`,
`sbx_write`) and releases the box (`sbx_release`). For fields of the
described types it also has `sbx_field_desc`, which gives you a field's kind
code and description, a typed `sbx_read_*` and `sbx_write_*` pair for
dates, times, datetimes, timedeltas, UUIDs, complex numbers, 16-bit and
32-bit floats, flags and the position of an enum member or literal value,
and `sbx_read_present`, which tells you whether an optional field holds a
value. A set or dict field also has the `sbx_set_*` and `sbx_dict_*` calls
of the section above. The fixed-width integers, `complex64` and `datetime64`
fields hold plain C types, so `sbx_read` and `sbx_write` copy them as they
are.

Waiting for changes, creating a box, `force_unlock` and `unlink` are only
in the C++ API, and `sharedbox_c.h` may be removed in a future major
version, so prefer `sharedbox.hpp` when you can use C++.

For a complete example, see
[`tests/cpp/consumer/`](https://github.com/jacopoabramo/sharedbox/blob/main/tests/cpp/consumer/),
a C library built this way against an installed wheel.

## Next steps

- [C and C++ interface](../reference/cpp-and-c-api.md): which calls may
  run on several threads, and how errors are returned
- [`sharedbox_c.h`](../reference/segment-layout.md#sharedbox_ch): what each
  function accepts and returns
