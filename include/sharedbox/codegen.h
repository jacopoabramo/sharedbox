/* What every header that python -m sharedbox.codegen writes shares: the names of the stored types whose bytes
 * a plain integer type would misdescribe, the checks of them, and in C++ the update every box shares. C99,
 * header-only. */
#ifndef SHAREDBOX_CODEGEN_H
#define SHAREDBOX_CODEGEN_H

#include <stddef.h>
#include <stdint.h>

typedef uint16_t sbx_float16;    /* IEEE binary16 bits */
typedef uint16_t sbx_bfloat16;   /* bfloat16 bits */
typedef int64_t sbx_datetime64;  /* nanoseconds since 1970-01-01 UTC */
#define SBX_NAT INT64_MIN        /* the sbx_datetime64 of NaT */
#define SBX_TIME_NAIVE 1         /* flags bit of a naive time or datetime */
#define SBX_TIME_FOLD 2          /* flags bit of the fold */
#define SBX_TIMED_MARK INT64_MIN /* a Timed timestamp the write replaces by its own time */

#ifdef __cplusplus
#define SHAREDBOX_ALIGNOF(type) alignof(type)
#else
#define SHAREDBOX_ALIGNOF(type) _Alignof(type)
#endif

#ifdef __cplusplus
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <string_view>
#include <type_traits>
#include <utility>

#include <sharedbox/sharedbox.hpp>

namespace sharedbox {
struct boolean {
    std::uint8_t byte;   // the stored byte, which validate reads
    boolean() = default; // trivial, so a struct stays a plain copy target
    constexpr boolean(bool b) noexcept : byte(b ? 1 : 0) {}
    template <class T> boolean(T) = delete; // s.armed = 7 does not compile
    constexpr operator bool() const noexcept { return byte != 0; }
};
static_assert(sizeof(boolean) == 1 && std::is_trivially_copyable_v<boolean> && std::is_standard_layout_v<boolean>);

// Takes the write lock, copies the record into a T, calls change(T &), stores the fields values_of gives and
// releases the lock, counting a write only on the fields whose bytes changed, and returns the stored value.
// Returns status::range when the record is not a T's size, when fits is false for the record change left, such as
// a text length above its capacity, or when a value does not fit its field, and the error of begin_record_write,
// such as status::lock_timeout, when the lock is not taken within lock_timeout. An exception from change, fits or
// values_of propagates after the lock is released, with the record untouched. values_of is called only when fits
// is true.
template <class T, class Fits, class Values, class F>
result<T> update_record(handle &box, Fits &&fits, Values &&values_of, F &&change, seconds lock_timeout) {
    static_assert(std::is_trivially_copyable_v<T>);
    if (box.record_size() != sizeof(T))
        return unexpected(status::range);
    const result<record_write> w = box.begin_record_write(lock_timeout);
    if (!w)
        return unexpected(w.error());
    T record{};
    std::byte *const bytes = reinterpret_cast<std::byte *>(&record);
    for (std::uint16_t i = 0; i < box.field_count(); ++i) {
        const std::span<const std::byte> held = box.held_bytes(*w, i);
        std::memcpy(bytes + box.field(i).offset, held.data(), held.size());
    }
    const T before = record;
    result<void> stored;
    try {
        std::forward<F>(change)(record);
        // Inside the try, so a fits or values_of that throws also releases the lock; nothing is stored before
        // values_of returns.
        if (fits(std::as_const(record)))
            stored = box.write_held(*w, values_of(std::as_const(record)));
        else
            stored = unexpected(status::range);
    } catch (...) {
        box.abort_record_write(*w);
        throw;
    }
    if (!stored) {
        box.abort_record_write(*w);
        return unexpected(stored.error());
    }
    // A fixed array, since an allocation that throws here would leave the lock held.
    std::array<std::uint16_t, max_fields> changed;
    std::size_t n = 0;
    for (std::uint16_t i = 0; i < box.field_count(); ++i) {
        const std::span<const std::byte> held = box.held_bytes(*w, i);
        const std::size_t offset = box.field(i).offset;
        if (std::memcmp(held.data(), reinterpret_cast<const std::byte *>(&before) + offset, held.size()) != 0)
            changed[n++] = i;
        // A store can write other bytes than change left, so the caller gets back what the box now holds.
        std::memcpy(bytes + offset, held.data(), held.size());
    }
    box.end_record_write(*w, std::span{changed.data(), n});
    return record;
}

// The bytes a str or bytes of the given capacity is stored as: its length, then its characters, zero after them
// up to the size, 4 + Capacity rounded up to a multiple of 4. The set and dict helpers take a text in this form.
// Empty when text is longer than Capacity.
template <std::uint32_t Capacity>
inline constexpr std::size_t text_size = static_cast<std::size_t>(detail::text_size(Capacity));
template <std::uint32_t Capacity>
std::optional<std::array<std::byte, text_size<Capacity>>> text_bytes(std::string_view text) noexcept {
    if (text.size() > Capacity)
        return std::nullopt;
    std::array<std::byte, text_size<Capacity>> bytes{};
    const auto length = static_cast<std::uint32_t>(text.size());
    std::memcpy(bytes.data(), &length, sizeof length);
    if (length != 0)
        std::memcpy(bytes.data() + sizeof length, text.data(), length);
    return bytes;
}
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

/* 1 when the n bytes at s are strict UTF-8: no overlong form, no surrogate, nothing above U+10FFFF and no sequence
 * cut short by the end; 0 otherwise. */
static inline int sbx_utf8_valid(const char *s, uint32_t n) {
    const unsigned char *p = (const unsigned char *)s;
    uint32_t i = 0;
    while (i < n) {
        const unsigned char lead = p[i];
        uint32_t more;                         /* continuation bytes after lead */
        unsigned char low = 0x80, high = 0xBF; /* range of the first of them */
        if (lead < 0x80) {
            ++i;
            continue;
        }
        if (lead < 0xC2) /* a continuation byte, or the lead of an overlong two-byte form */
            return 0;
        if (lead < 0xE0) {
            more = 1;
        } else if (lead < 0xF0) {
            more = 2;
            if (lead == 0xE0)
                low = 0xA0; /* E0 80 to 9F is overlong */
            if (lead == 0xED)
                high = 0x9F; /* ED A0 to BF is a surrogate */
        } else if (lead < 0xF5) {
            more = 3;
            if (lead == 0xF0)
                low = 0x90; /* F0 80 to 8F is overlong */
            if (lead == 0xF4)
                high = 0x8F; /* F4 90 to BF is above U+10FFFF */
        } else {
            return 0;
        }
        if (n - i <= more || p[i + 1] < low || p[i + 1] > high)
            return 0;
        for (uint32_t k = 2; k <= more; ++k)
            if ((p[i + k] & 0xC0) != 0x80)
                return 0;
        i += more + 1;
    }
    return 1;
}

#endif /* SHAREDBOX_CODEGEN_H */
