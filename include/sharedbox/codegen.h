/* What every header that python -m sharedbox.codegen writes shares: the names of the stored types whose bytes
 * a plain integer type would misdescribe, and the checks of them. C99, header-only. */
#ifndef SHAREDBOX_CODEGEN_H
#define SHAREDBOX_CODEGEN_H

#include <stddef.h>
#include <stdint.h>

typedef uint16_t sbx_float16;   /* IEEE binary16 bits */
typedef uint16_t sbx_bfloat16;  /* bfloat16 bits */
typedef int64_t sbx_datetime64; /* nanoseconds since 1970-01-01 UTC */
#define SBX_NAT INT64_MIN       /* the sbx_datetime64 of NaT */

#ifdef __cplusplus
#define SHAREDBOX_ALIGNOF(type) alignof(type)
#else
#define SHAREDBOX_ALIGNOF(type) _Alignof(type)
#endif

#ifdef __cplusplus
#include <cstdint>
#include <type_traits>

namespace sharedbox {
struct boolean {
    std::uint8_t byte;   // the stored byte, which validate reads
    boolean() = default; // trivial, so a struct stays a plain copy target
    constexpr boolean(bool b) noexcept : byte(b ? 1 : 0) {}
    template <class T> boolean(T) = delete; // s.armed = 7 does not compile
    constexpr operator bool() const noexcept { return byte != 0; }
};
static_assert(sizeof(boolean) == 1 && std::is_trivially_copyable_v<boolean> && std::is_standard_layout_v<boolean>);
} // namespace sharedbox
typedef sharedbox::boolean sbx_bool;
#else
typedef uint8_t sbx_bool; /* one byte, 0 or 1; validate refuses any other */
#endif

/* 1 when each of the n bytes at bytes is 0 or 1, the bytes of a valid sbx_bool array; 0 otherwise. */
static inline int sbx_bools_valid(const void *bytes, size_t n) {
    const uint8_t *b = (const uint8_t *)bytes;
    for (size_t i = 0; i < n; ++i)
        if (b[i] > 1)
            return 0;
    return 1;
}

#endif /* SHAREDBOX_CODEGEN_H */
