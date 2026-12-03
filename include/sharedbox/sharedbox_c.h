/* sharedbox_c.h: a minimal C interface to sharedbox.hpp, which may be removed in a future major version.
 *
 * C99. The functions are defined in sharedbox_c.cpp: a C program compiles that file with a C++20 compiler
 * next to its own sources, which the CMake target sharedbox::c does for it. The status codes have the
 * values of sharedbox::status.
 */
#ifndef SHAREDBOX_SHAREDBOX_C_H
#define SHAREDBOX_SHAREDBOX_C_H

#include <stddef.h>
#include <stdint.h>

/* Hidden visibility gives each program or library that compiles sharedbox_c.cpp its own sbx_* functions,
 * which never resolve to another library's copy. A Windows DLL exports only what it marks for export, so
 * the macro is empty there. */
#if !defined(_WIN32) && (defined(__GNUC__) || defined(__clang__))
#define SBX_API __attribute__((visibility("hidden")))
#else
#define SBX_API
#endif

#ifdef __cplusplus
extern "C" {
#endif

#define SBX_OK 0
#define SBX_E_EXISTS (-1)
#define SBX_E_NOT_FOUND (-2)
#define SBX_E_LAYOUT (-3)
#define SBX_E_SCHEMA (-4)
#define SBX_E_CORRUPT (-5)
#define SBX_E_LOCK_TIMEOUT (-6)
#define SBX_E_TIMEOUT (-7)
#define SBX_E_NO_SLOT (-8)
#define SBX_E_RANGE (-9)
#define SBX_E_OS (-10)
#define SBX_E_KIND (-11)
#define SBX_E_FOREIGN (-12)
#define SBX_E_BUSY (-13)
#define SBX_E_ENDED (-14)
#define SBX_E_INTERRUPTED (-15)
#define SBX_E_METADATA_FULL (-17)
#define SBX_E_UNSUPPORTED (-18)

/* A handle on one segment, as a "sharedbox_box" or "sharedbox_stream" capsule carries it between builds.
 * private_data belongs to the build that made the handle, and only its release reads it. */
typedef struct sbx_handle {
    uint16_t layout_major, layout_minor;
    uint32_t handle_version;
    void *base;
    uint64_t size;
    const char *name;
    void (*release)(struct sbx_handle *);
    void *private_data;
} sbx_handle;

/* Bytes for one field in the record encoding, without the length prefix of str, bytes and decimal. */
typedef struct sbx_value {
    uint16_t field;
    const void *data;
    size_t len;
} sbx_value;

/* A time of day: wall-clock microseconds since midnight, minutes east of UTC (0 when naive), and
 * Python's naive and fold flags as 0 or 1. */
typedef struct sbx_time {
    int64_t micros;
    int16_t offset_minutes;
    uint8_t naive, fold;
} sbx_time;

/* A date and time: microseconds since 1970-01-01T00:00, wall time when naive and UTC when aware. */
typedef struct sbx_datetime {
    int64_t micros;
    int16_t offset_minutes;
    uint8_t naive, fold;
} sbx_datetime;

typedef struct sbx_timedelta {
    int32_t days, seconds, microseconds;
} sbx_timedelta;

/* Opens the box called name, waiting up to timeout seconds for a creator that has not finished.
 * SBX_E_UNSUPPORTED for a box holding, inside a field, a kind this header does not know. */
SBX_API int sbx_open(const char *name, double timeout, sbx_handle *out);

/* Takes over the handle of a capsule made by another build: checks its segment as sbx_open does, and
 * on success clears capsule->release, so releasing out is what releases the capsule's handle. */
SBX_API int sbx_import(sbx_handle *capsule, sbx_handle *out);

/* Copies the field's stored bytes into buf. If they are longer than cap, nothing is copied, *len gets
 * their length and the call returns SBX_E_RANGE. len and version may be NULL. A list, set or dict field
 * gives its whole capacity: the length, then every slot, used or not. */
SBX_API int sbx_read(const sbx_handle *h, uint16_t field, void *buf, size_t cap, size_t *len, uint64_t *version);

/* Writes every value under one lock, so readers see all of them or none. SBX_E_RANGE for a field of a
 * kind this header does not know. A list, set or dict value is its length and the slots it uses, no more.
 * A max_array value is its 64-byte shape line and the elements that shape holds, no more. A timestamp equal
 * to INT64_MIN in a timed value is stored as the time of the write, in nanoseconds since the Unix epoch.
 * The bytes of an attribute field move as they are, at the field's full size, without the request protocol. */
SBX_API int sbx_write(sbx_handle *h, const sbx_value *values, size_t n, double lock_timeout);

/* The schema hash the box was created with; compare it with the one the caller expects. 0 when h was
 * not made by sbx_open or sbx_import, or has been released. */
SBX_API uint64_t sbx_schema_hash(const sbx_handle *h);

/* The kind code of a field and its description's bytes, valid until h is released; *desc is NULL and
 * *len 0 for a kind without a description. */
SBX_API int sbx_field_desc(const sbx_handle *h, uint16_t field, uint8_t *kind, const void **desc, size_t *len);

/* Typed reads and writes. A read gives SBX_E_RANGE for a field of another kind and SBX_E_CORRUPT for a
 * stored value no Python value has; a write gives SBX_E_RANGE for a value out of range. */
SBX_API int sbx_read_complex(const sbx_handle *h, uint16_t field, double out[2]);
SBX_API int sbx_write_complex(sbx_handle *h, uint16_t field, const double value[2], double lock_timeout);
/* A write rounds value to the field's width; a finite value past it gives SBX_E_RANGE. */
SBX_API int sbx_read_float16(const sbx_handle *h, uint16_t field, float *out);
SBX_API int sbx_write_float16(sbx_handle *h, uint16_t field, double value, double lock_timeout);
SBX_API int sbx_read_float32(const sbx_handle *h, uint16_t field, float *out);
SBX_API int sbx_write_float32(sbx_handle *h, uint16_t field, double value, double lock_timeout);
/* A date as date.toordinal(): 1 is 0001-01-01. */
SBX_API int sbx_read_date(const sbx_handle *h, uint16_t field, int32_t *ordinal);
SBX_API int sbx_write_date(sbx_handle *h, uint16_t field, int32_t ordinal, double lock_timeout);
SBX_API int sbx_read_time(const sbx_handle *h, uint16_t field, sbx_time *out);
SBX_API int sbx_write_time(sbx_handle *h, uint16_t field, const sbx_time *value, double lock_timeout);
SBX_API int sbx_read_datetime(const sbx_handle *h, uint16_t field, sbx_datetime *out);
SBX_API int sbx_write_datetime(sbx_handle *h, uint16_t field, const sbx_datetime *value, double lock_timeout);
SBX_API int sbx_read_timedelta(const sbx_handle *h, uint16_t field, sbx_timedelta *out);
SBX_API int sbx_write_timedelta(sbx_handle *h, uint16_t field, const sbx_timedelta *value, double lock_timeout);
/* A UUID's 16 bytes in network order, as uuid.UUID.bytes. */
SBX_API int sbx_read_uuid(const sbx_handle *h, uint16_t field, uint8_t out[16]);
SBX_API int sbx_write_uuid(sbx_handle *h, uint16_t field, const uint8_t value[16], double lock_timeout);
/* The position of an enum member or literal value, in declaration order. */
SBX_API int sbx_read_position(const sbx_handle *h, uint16_t field, uint16_t *position);
SBX_API int sbx_write_position(sbx_handle *h, uint16_t field, uint16_t position, double lock_timeout);
SBX_API int sbx_read_flag(const sbx_handle *h, uint16_t field, uint64_t *bits);
SBX_API int sbx_write_flag(sbx_handle *h, uint16_t field, uint64_t bits, double lock_timeout);
/* Whether an optional field holds a value: *present is 1 if so, 0 for None. */
SBX_API int sbx_read_present(const sbx_handle *h, uint16_t field, int *present);

/* The set and dict helpers of bounded.hpp, for a top-level set or dict field. bytes and size are the field's
 * whole bytes in the caller's own copy, such as sbx_read gives: the length, then every slot. A call changes or
 * searches that copy, never the box, so a change is stored by sbx_write of the length and the slots in use.
 * element, key and value point to as many bytes as the field's element, key or value takes. A change stores the
 * element or key as Python does, with its padding zero, -0.0 as 0.0 and the fold bit of a naive time 0, so Python
 * reads the result as the same set or dict and finds each element. SBX_E_RANGE for a field of another kind, a
 * size other than the field's, a NULL pointer, an element, key or value Python refuses, such as a NaN, an aware
 * time or a str over its capacity, or a new element or key when the set or dict is full; SBX_E_CORRUPT for a
 * length above the capacity; SBX_E_OS when a copy of the element or key cannot be allocated. */

/* *added is 1 if the call stored element, 0 if an equal element was already stored. */
SBX_API int sbx_set_add(const sbx_handle *h, uint16_t field, void *bytes, size_t size, const void *element,
                        int *added);
/* *found is 1 if an element equal to element is stored, 0 if not or if Python refuses element. */
SBX_API int sbx_set_contains(const sbx_handle *h, uint16_t field, const void *bytes, size_t size,
                             const void *element, int *found);
/* Removes the equal element and moves the later ones down; *erased is 1 if one was stored, 0 if not. */
SBX_API int sbx_set_erase(const sbx_handle *h, uint16_t field, void *bytes, size_t size, const void *element,
                          int *erased);
/* Stores value under key, replacing the value of an equal key; a new key goes after the others. */
SBX_API int sbx_dict_put(const sbx_handle *h, uint16_t field, void *bytes, size_t size, const void *key,
                         const void *value);
/* *found is 1 if a key equal to key is stored, and then *slot, if it is not NULL, is the index of its slot, the
 * first being 0; *found is 0 if not or if Python refuses key. */
SBX_API int sbx_dict_find(const sbx_handle *h, uint16_t field, const void *bytes, size_t size, const void *key,
                          size_t *slot, int *found);
/* Removes the equal key and its value and moves the later slots down; *erased is 1 if one was stored, 0 if not. */
SBX_API int sbx_dict_erase(const sbx_handle *h, uint16_t field, void *bytes, size_t size, const void *key,
                           int *erased);

/* The newest version of the box's metadata; 0 when it has none or h was not made by sbx_open or
 * sbx_import. */
SBX_API uint64_t sbx_metadata_head(const sbx_handle *h);

/* Copies the document of the given version into out. If it is longer than cap, nothing is copied, *len
 * gets its length and the call returns SBX_E_RANGE. SBX_E_NOT_FOUND when the box does not hold that
 * version. len may be NULL. */
SBX_API int sbx_read_metadata(const sbx_handle *h, uint64_t version, void *out, size_t cap, size_t *len);

/* Adds the document as the next version, as one write under the write lock, and stores the version in
 * *version if that is not NULL. The document must be one CBOR item of the subset the metadata allows:
 * SBX_E_RANGE otherwise or when it is too long, SBX_E_METADATA_FULL for a box with no metadata. */
SBX_API int sbx_add_metadata(sbx_handle *h, const void *doc, size_t len, double lock_timeout, uint64_t *version);

/* Releases any handle, including one from another build; h itself may then be reused or freed. */
SBX_API void sbx_release(sbx_handle *h);

#ifdef __cplusplus
}
#endif

#endif
