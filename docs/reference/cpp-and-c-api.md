---
icon: lucide/file-code
---

# C and C++ interface

C and C++ code reaches a box through the headers that come with the
`sharedbox` wheel, in the folder that [`get_include`][sharedbox.get_include]
returns. This page says where each one is specified; to get started, follow
[How to accept a box in a C++ extension](../how-to/accept-a-box-in-cpp.md)
instead.

| Header | What it declares | Specified in |
| --- | --- | --- |
| [`sharedbox/sharedbox.hpp`](https://github.com/jacopoabramo/sharedbox/blob/main/include/sharedbox/sharedbox.hpp), which includes `core.hpp` and `box.hpp` | the C++20 API: `sharedbox::handle`, `sharedbox::result`, `sharedbox::error`, `sharedbox::status`, `sharedbox::type_view` and the `encode_*` and `decode_*` functions of the value types; the inline namespace is `v4` | [`sharedbox.hpp`](segment-layout.md#sharedboxhpp) |
| [`sharedbox/sharedbox_c.h`](https://github.com/jacopoabramo/sharedbox/blob/main/include/sharedbox/sharedbox_c.h) | the `sbx_*` C functions, including `sbx_field_desc`, the typed reads and writes and the set and dict calls, and the status codes | [`sharedbox_c.h`](segment-layout.md#sharedbox_ch) |
| [`sharedbox/python.hpp`](https://github.com/jacopoabramo/sharedbox/blob/main/include/sharedbox/python.hpp), which includes `Python.h` and `sharedbox.hpp` | `sharedbox::python::take_box` and `take_stream`, which take a box or a stream from a Python object and check its schema hash; they use the Limited API of Python 3.11 and need the GIL; they raise `TypeError` for an object that offers none or another schema hash, `ValueError` for a capsule the header cannot open, and pass on what the object's dunder raises | [How to accept a box in a C++ extension](../how-to/accept-a-box-in-cpp.md#take-the-box-from-the-capsule) |
| [`sharedbox/codegen.h`](https://github.com/jacopoabramo/sharedbox/blob/main/include/sharedbox/codegen.h), C99, which in C++ includes `sharedbox.hpp` | what every header that `python -m sharedbox.codegen` writes includes: the member types `sbx_bool` (a `uint8_t` in C, `sharedbox::boolean` in C++), `sbx_float16`, `sbx_bfloat16` and `sbx_datetime64`, the constants `SBX_NAT`, `SBX_TIME_NAIVE`, `SBX_TIME_FOLD` and `SBX_TIMED_MARK`, the checks `sbx_bools_valid` and `sbx_utf8_valid`, and in C++ `sharedbox::update_record`, which the generated `update` calls, and `sharedbox::text_bytes`, which its set and dict functions call and which returns a `str` or `bytes` in its stored size, `4 + Capacity` rounded up to a multiple of 4 | [How to generate a C and C++ header from your types](../how-to/generate-a-header-for-cpp.md#member-types) |
| `sharedbox.hpp` and `sharedbox_c.h` | `sbx_handle`, the struct a capsule holds | [Capsule handle](segment-layout.md#capsule-handle) |

A C++ program that changes a field from what the box holds, such as an
increment, holds the write lock across its read and its write with
`handle::begin_record_write`, `held_bytes`, `write_held` and
`end_record_write`, or `abort_record_write` to give the lock back unchanged;
[`sharedbox.hpp`](segment-layout.md#sharedboxhpp) specifies them. The C
functions have no counterpart.

The Python side of the exchange, `__sharedbox_box__` and the capsule it
returns, is specified in
[The PyCapsule interface](segment-layout.md#the-pycapsule-interface). The
CMake targets are in [Build and packaging](segment-layout.md#build-and-packaging).

## Thread safety

Which calls you may make from several threads on one
[handle](../explanation/glossary.md#handle) is the same whether you use
`sharedbox::handle` or an `sbx_handle` with the C functions. The rules are
listed in [`sharedbox.hpp`](segment-layout.md#sharedboxhpp).

## Errors

- [Implementation language](segment-layout.md#implementation-language):
  `sharedbox::result<T>`, which every C++ call that can fail returns, its
  `sharedbox::error`, and `to_expected` and `from_expected` on C++23
- [`sharedbox.hpp`](segment-layout.md#sharedboxhpp): what each
  `sharedbox::status` means, including `status::os`, `status::kind_mismatch`
  (a segment of another kind), `status::foreign` (a magic this version
  does not know) and `status::unsupported` (a kind this version does not
  know, which no call of this version gives)
- [`sharedbox_c.h`](segment-layout.md#sharedbox_ch): the `SBX_OK` and
  `SBX_E_*` codes the C functions return, including `SBX_E_KIND` (-11),
  `SBX_E_FOREIGN` (-12) and `SBX_E_UNSUPPORTED` (-18)
