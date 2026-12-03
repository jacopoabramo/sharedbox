/* A C library that takes a box out of a "sharedbox_box" capsule; tests/test_capsule.py loads it with ctypes. */
#include <sharedbox/sharedbox_c.h>

#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define CONSUMER_API __declspec(dllexport)
#else
#define CONSUMER_API __attribute__((visibility("default")))
#endif

/* Takes the capsule's handle; NULL if it is not a box or not one of the expected schema. */
CONSUMER_API sbx_handle *consumer_take(sbx_handle *capsule_handle, uint64_t schema_hash) {
    sbx_handle *own = (sbx_handle *)malloc(sizeof *own);
    if (own == NULL)
        return NULL;
    if (sbx_import(capsule_handle, own) != SBX_OK) {
        free(own);
        return NULL;
    }
    if (sbx_schema_hash(own) != schema_hash) {
        sbx_release(own);
        free(own);
        return NULL;
    }
    return own;
}

CONSUMER_API int consumer_read_int(const sbx_handle *h, uint16_t field, int64_t *out) {
    return sbx_read(h, field, out, sizeof *out, NULL, NULL);
}

CONSUMER_API int consumer_write_int(sbx_handle *h, uint16_t field, int64_t value) {
    sbx_value v;
    v.field = field;
    v.data = &value;
    v.len = sizeof value;
    return sbx_write(h, &v, 1, 1.0);
}

CONSUMER_API int consumer_read_datetime(const sbx_handle *h, uint16_t field, int64_t *micros, int16_t *offset) {
    sbx_datetime value;
    int rc = sbx_read_datetime(h, field, &value);
    if (rc == SBX_OK) {
        *micros = value.micros;
        *offset = value.offset_minutes;
    }
    return rc;
}

CONSUMER_API int consumer_read_position(const sbx_handle *h, uint16_t field, uint16_t *position) {
    return sbx_read_position(h, field, position);
}

CONSUMER_API int consumer_read_float32(const sbx_handle *h, uint16_t field, float *out) {
    return sbx_read_float32(h, field, out);
}

CONSUMER_API void consumer_release(sbx_handle *h) {
    sbx_release(h);
    free(h);
}

/* Reads the set of int8 at field, adds element to it twice through sbx_set_add, as a C library would, and writes
 * the set back. *first and *second get 1 if that call added the element, 0 if it was already there. The set's
 * bytes are its u32 length, then one byte per element from byte 4. */
CONSUMER_API int consumer_set_add_twice(sbx_handle *h, uint16_t field, int8_t element, int *first, int *second) {
    uint8_t bytes[64];
    size_t size = 0;
    uint32_t length;
    sbx_value value;
    int rc = sbx_read(h, field, bytes, sizeof bytes, &size, NULL);
    if (rc != SBX_OK)
        return rc;
    rc = sbx_set_add(h, field, bytes, size, &element, first);
    if (rc == SBX_OK)
        rc = sbx_set_add(h, field, bytes, size, &element, second);
    if (rc != SBX_OK)
        return rc;
    memcpy(&length, bytes, sizeof length);
    value.field = field;
    value.data = bytes;
    value.len = 4 + length;
    return sbx_write(h, &value, 1, 1.0);
}

/* Reads the set of int8 at field, then asks sbx_set_contains about element, erases it with sbx_set_erase, asks
 *
 * again and writes the set back. The answers go to *before, *erased and *after. */
CONSUMER_API int consumer_set_erase(sbx_handle *h, uint16_t field, int8_t element, int *before, int *erased,
                                    int *after) {
    uint8_t bytes[64];
    size_t size = 0;
    uint32_t length;
    sbx_value value;
    int rc = sbx_read(h, field, bytes, sizeof bytes, &size, NULL);
    if (rc == SBX_OK)
        rc = sbx_set_contains(h, field, bytes, size, &element, before);
    if (rc == SBX_OK)
        rc = sbx_set_erase(h, field, bytes, size, &element, erased);
    if (rc == SBX_OK)
        rc = sbx_set_contains(h, field, bytes, size, &element, after);
    if (rc != SBX_OK)
        return rc;
    memcpy(&length, bytes, sizeof length);
    value.field = field;
    value.data = bytes;
    value.len = 4 + length;
    return sbx_write(h, &value, 1, 1.0);
}

/* Reads the dict of int16 keys and bool values at field and puts key, then key + 1, under the value 1, finds
 *
 * the slot of key + 1, erases key, looks for it again and writes the dict back. The answers go to *slot, *erased

 * * and *after, the last being whether key is still found. The dict's bytes are its u32 length, then 4 bytes for

 * * each pair from byte 4. */
CONSUMER_API int consumer_dict_ops(sbx_handle *h, uint16_t field, int16_t key, size_t *slot, int *erased,
                                   int *after) {
    uint8_t bytes[64], yes = 1;
    size_t size = 0;
    uint32_t length;
    int16_t next = (int16_t)(key + 1);
    int found = 0;
    sbx_value value;
    int rc = sbx_read(h, field, bytes, sizeof bytes, &size, NULL);
    if (rc == SBX_OK)
        rc = sbx_dict_put(h, field, bytes, size, &key, &yes);
    if (rc == SBX_OK)
        rc = sbx_dict_put(h, field, bytes, size, &next, &yes);
    if (rc == SBX_OK)
        rc = sbx_dict_find(h, field, bytes, size, &next, slot, &found);
    if (rc == SBX_OK && !found)
        return SBX_E_NOT_FOUND;
    if (rc == SBX_OK)
        rc = sbx_dict_erase(h, field, bytes, size, &key, erased);
    if (rc == SBX_OK)
        rc = sbx_dict_find(h, field, bytes, size, &key, NULL, after);
    if (rc != SBX_OK)
        return rc;
    memcpy(&length, bytes, sizeof length);
    value.field = field;
    value.data = bytes;
    value.len = 4 + 4 * (size_t)length;
    return sbx_write(h, &value, 1, 1.0);
}
