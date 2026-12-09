// bounded.hpp: the one form a set element or dict key is stored in, and helpers that change a set or dict
// field through it.
#ifndef SHAREDBOX_BOUNDED_HPP
#define SHAREDBOX_BOUNDED_HPP

#include <sharedbox/core.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <new>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace sharedbox {
inline namespace v4 {
namespace detail {

// The guard of a key check that applies whatever the other bytes hold.
inline constexpr std::uint32_t no_guard = UINT32_MAX;

// A member of a key whose stored bytes need checking: a float, complex, datetime, time or datetime64 at
// offset. A check inside an optional runs only when the byte at guard, its presence byte, is 1.
struct key_check {
    std::uint32_t offset;
    std::uint8_t kind;
    std::uint32_t guard = no_guard;
};

// How the bytes of a key are checked and compared.
struct key_plan {
    // The bytes that count when keys are compared: 0xff except each datetime and time fold bit. Empty when
    // no bit is masked, so keys compare whole.
    std::vector<std::byte> mask;
    // Empty for a key of int, str or enum, whose stored bytes are compared as they are.
    std::vector<key_check> checks;
    // The size of a key, at the start of its slot.
    std::uint32_t size = 0;
};

// Whether the IEEE 754 number whose bits at p are of type Bits is not a nan; a -0.0 there becomes 0.0.
template <class Bits> bool number_key(std::byte *p, Bits exponent, Bits fraction) noexcept {
    Bits bits;
    std::memcpy(&bits, p, sizeof bits);
    if ((bits & exponent) == exponent && (bits & fraction) != 0)
        return false;
    if (bits == Bits(Bits{1} << (sizeof(Bits) * 8 - 1))) {
        bits = 0;
        std::memcpy(p, &bits, sizeof bits);
    }
    return true;
}

inline bool double_key(std::byte *p) noexcept {
    return number_key<std::uint64_t>(p, 0x7ff0000000000000, 0x000fffffffffffff);
}

inline bool float_key(std::byte *p) noexcept { return number_key<std::uint32_t>(p, 0x7f800000, 0x007fffff); }

inline void add_checks(const type_view &t, std::uint32_t at, std::uint32_t guard, key_plan &plan) {
    switch (t.kind()) {
    case kind_float:
    case kind_float16:
    case kind_float32:
    case kind_complex:
    case kind_complex64:
    case kind_datetime64:
        plan.checks.push_back({at, t.kind(), guard});
        return;
    case kind_time:
    case kind_datetime:
        plan.checks.push_back({at, t.kind(), guard});
        // Byte 10 holds the flags; bit 1, the fold, does not change which value a naive key is.
        plan.mask[at + 10] &= std::byte{0xfd};
        return;
    case kind_optional:
        // An absent optional's bytes are zero, so only the nearest presence byte needs testing.
        add_checks(t.member(0), at + t.member_offset(0), at, plan);
        return;
    case kind_record:
    case kind_tuple:
        for (std::uint16_t i = 0; i < t.count(); ++i)
            add_checks(t.member(i), at + t.member_offset(i), guard, plan);
        return;
    default:
        return;
    }
}

// The plan of keys of type key, records and optionals included.
inline key_plan plan_of(const type_view &key) {
    key_plan plan;
    plan.size = key.size();
    plan.mask.assign(key.size(), std::byte{0xff});
    add_checks(key, 0, no_guard, plan);
    if (std::ranges::all_of(plan.mask, [](std::byte b) { return b == std::byte{0xff}; }))
        plan.mask.clear();
    return plan;
}

// The end of the message saying why a key member of the given kind at at is refused, or nullptr when it is
// not; stores a -0.0 there as 0.0.
inline const char *member_refusal(std::uint8_t kind, std::byte *at) noexcept {
    switch (kind) {
    case kind_float:
        return double_key(at) ? nullptr : "takes no nan keys";
    case kind_complex:
        return double_key(at) && double_key(at + 8) ? nullptr : "takes no nan keys";
    case kind_float32:
        return float_key(at) ? nullptr : "takes no nan keys";
    case kind_complex64:
        return float_key(at) && float_key(at + 4) ? nullptr : "takes no nan keys";
    case kind_float16:
        return number_key<std::uint16_t>(at, 0x7c00, 0x03ff) ? nullptr : "takes no nan keys";
    case kind_datetime64: {
        std::int64_t ticks;
        std::memcpy(&ticks, at, sizeof ticks);
        return ticks == (std::numeric_limits<std::int64_t>::min)() ? "takes no NaT keys" : nullptr;
    }
    case kind_datetime:
    case kind_time:
        // Byte 10 holds the flags, bit 0 naive.
        if ((at[10] & std::byte{1}) == std::byte{0})
            return kind == kind_datetime ? "takes only naive datetime keys" : "takes only naive time keys";
        return nullptr;
    default:
        return nullptr;
    }
}

// The end of the message saying why key is refused, or nullptr when it is not; stores a -0.0 in it as 0.0.
inline const char *canonical(const key_plan &plan, std::byte *key) noexcept {
    for (const key_check &c : plan.checks) {
        if (c.guard != no_guard && key[c.guard] != std::byte{1})
            continue;
        if (const char *refused = member_refusal(c.kind, key + c.offset))
            return refused;
    }
    return nullptr;
}

// Whether keys a and b are equal: their bytes, masked by the plan, are.
inline bool same(const key_plan &plan, const std::byte *a, const std::byte *b) noexcept {
    if (plan.mask.empty())
        return std::memcmp(a, b, plan.size) == 0;
    for (std::uint32_t i = 0; i < plan.size; ++i)
        if (((a[i] ^ b[i]) & plan.mask[i]) != std::byte{0})
            return false;
    return true;
}

// As canonical with the plan of t, walking t instead: false for a key it refuses, and a naive time's or
// datetime's fold bit, which keys do not compare, set to 0.
inline bool canonical_key(const type_view &t, std::byte *key) noexcept {
    switch (t.kind()) {
    case kind_time:
    case kind_datetime:
        if (member_refusal(t.kind(), key) != nullptr)
            return false;
        key[10] &= std::byte{0xfd};
        return true;
    case kind_optional:
        return key[0] != std::byte{1} || canonical_key(t.member(0), key + t.member_offset(0));
    case kind_record:
    case kind_tuple:
        for (std::uint16_t i = 0; i < t.count(); ++i)
            if (!canonical_key(t.member(i), key + t.member_offset(i)))
                return false;
        return true;
    default:
        return member_refusal(t.kind(), key) == nullptr;
    }
}

// Whether byte at of a key of type t is the flags byte of a time or datetime, whose fold bit keys do not
// compare; only the members plan_of reaches count.
inline bool fold_byte(const type_view &t, std::size_t at) noexcept {
    switch (t.kind()) {
    case kind_time:
    case kind_datetime:
        return at == 10;
    case kind_optional:
    case kind_record:
    case kind_tuple:
        for (std::uint16_t i = 0; i < t.count(); ++i) {
            const std::size_t offset = t.member_offset(i);
            if (at >= offset && at - offset < t.member(i).size())
                return fold_byte(t.member(i), at - offset);
        }
        return false;
    default:
        return false;
    }
}

// Whether keys a and b of type t are equal: their bytes are, but for the fold bits fold_byte names.
inline bool same_key(const type_view &t, const std::byte *a, const std::byte *b) noexcept {
    for (std::size_t i = 0; i < t.size(); ++i) {
        const std::byte differ = a[i] ^ b[i];
        if (differ != std::byte{0} && (differ != std::byte{2} || !fold_byte(t, i)))
            return false;
    }
    return true;
}

// Whether bytes hold a value of type t that Python's encoder can write, checked as a reader checks it: each
// bool, presence byte, union tag, enum or literal position and length, each date, time, datetime and
// timedelta in range, and a str's bytes UTF-8. The bytes a value leaves unused are not read.
inline bool well_formed(const type_view &t, const std::byte *bytes) noexcept {
    const std::span<const std::byte> value(bytes, t.size());
    switch (t.kind()) {
    case kind_bool:
        return decode_bool(value).has_value();
    case kind_str:
    case kind_bytes:
    case kind_decimal: {
        const auto length = load<std::uint32_t>(value, 0);
        return length <= t.capacity() &&
               (t.kind() != kind_str || utf8_ok({reinterpret_cast<const char *>(bytes + 4), length}));
    }
    case kind_date:
        return decode_date(value).has_value();
    case kind_time:
        return decode_time(value).has_value();
    case kind_datetime:
        return decode_datetime(value).has_value();
    case kind_timedelta:
        return decode_timedelta(value).has_value();
    case kind_enum:
    case kind_literal:
        return decode_position(t, value).has_value();
    case kind_optional: {
        const result<bool> present = decode_present(value);
        return present && (!*present || well_formed(t.member(0), bytes + t.member_offset(0)));
    }
    case kind_union: {
        const result<std::uint8_t> tag = decode_tag(t, value);
        return tag && well_formed(t.member(*tag), bytes + t.member_offset(*tag));
    }
    case kind_record:
    case kind_tuple:
    case kind_timed:
        for (std::uint16_t i = 0; i < t.count(); ++i)
            if (!well_formed(t.member(i), bytes + t.member_offset(i)))
                return false;
        return true;
    case kind_list:
    case kind_set:
    case kind_dict: {
        const result<std::uint32_t> length = decode_length(t, value);
        if (!length)
            return false;
        for (std::uint32_t i = 0; i < *length; ++i) {
            const std::byte *slot = bytes + t.slots() + std::size_t{i} * t.stride();
            for (std::uint16_t k = 0; k < t.count(); ++k)
                if (!well_formed(t.member(k), slot + (t.kind() == kind_dict ? t.member_offset(k) : 0)))
                    return false;
        }
        return true;
    }
    default:
        return true;
    }
}

inline void zero_range(std::byte *bytes, std::size_t from, std::size_t to) noexcept {
    if (from < to)
        std::memset(bytes + from, 0, to - from);
}

inline void zero_unused(const type_view &t, std::byte *bytes) noexcept;

// Zeroes the bytes of a list, set or dict slot that its element, or its key and value, leave unused.
inline void zero_slot(const type_view &t, std::byte *slot) noexcept {
    const std::uint16_t members = t.kind() == kind_dict ? 2 : 1;
    std::size_t end = 0;
    for (std::uint16_t k = 0; k < members; ++k) {
        // A list or set element starts its slot; a dict's key and value sit at their offsets in it.
        const std::size_t at = t.kind() == kind_dict ? t.member_offset(k) : 0;
        zero_range(slot, end, at);
        zero_unused(t.member(k), slot + at);
        end = at + t.member(k).size();
    }
    zero_range(slot, end, t.stride());
}

// Zeroes member i of t at its offset, the bytes between from and it, and the bytes after it up to t's end.
inline void zero_around(const type_view &t, std::uint16_t i, std::byte *bytes, std::size_t from) noexcept {
    const std::uint32_t at = t.member_offset(i);
    zero_range(bytes, from, at);
    zero_unused(t.member(i), bytes + at);
    zero_range(bytes, at + t.member(i).size(), t.size());
}

// Zeroes every byte of a value of type t that no member covers: padding, a str's or bytes' bytes after its
// length, the reserved bytes of a time or datetime, an absent optional's value, a union's bytes past its
// selected member and the slots past a collection's length. A length or tag a value of t cannot hold leaves
// the bytes it governs as they are.
inline void zero_unused(const type_view &t, std::byte *bytes) noexcept {
    switch (t.kind()) {
    case kind_str:
    case kind_bytes:
    case kind_decimal: {
        std::uint32_t length;
        std::memcpy(&length, bytes, sizeof length);
        if (length <= t.capacity())
            zero_range(bytes, 4 + std::size_t{length}, t.size());
        return;
    }
    case kind_time:
    case kind_datetime:
        zero_range(bytes, 11, 16);
        return;
    case kind_optional:
        if (bytes[0] == std::byte{1})
            zero_around(t, 0, bytes, 1);
        else
            zero_range(bytes, 1, t.size());
        return;
    case kind_union:
        if (const auto tag = static_cast<std::uint8_t>(bytes[0]); tag < t.count())
            zero_around(t, tag, bytes, 1);
        return;
    case kind_timed: {
        // The timestamp follows the value at the next multiple of 8.
        const std::size_t stamp = round_up(t.member(0).size(), 8);
        zero_unused(t.member(0), bytes);
        zero_range(bytes, t.member(0).size(), stamp);
        zero_range(bytes, stamp + 8, t.size());
        return;
    }
    case kind_record:
    case kind_tuple: {
        // The creator chooses the offsets, which need not follow the order members are listed in, so
        // each step takes the member that starts first after the bytes already covered.
        std::size_t covered = 0;
        for (;;) {
            std::uint16_t next = t.count();
            for (std::uint16_t i = 0; i < t.count(); ++i)
                if (t.member_offset(i) >= covered &&
                    (next == t.count() || t.member_offset(i) < t.member_offset(next)))
                    next = i;
            if (next == t.count())
                break;
            zero_range(bytes, covered, t.member_offset(next));
            zero_unused(t.member(next), bytes + t.member_offset(next));
            covered = t.member_offset(next) + std::size_t{t.member(next).size()};
        }
        zero_range(bytes, covered, t.size());
        return;
    }
    case kind_list:
    case kind_set:
    case kind_dict: {
        std::uint32_t length;
        std::memcpy(&length, bytes, sizeof length);
        if (length > t.capacity())
            return;
        zero_range(bytes, 4, t.slots());
        for (std::uint32_t i = 0; i < length; ++i)
            zero_slot(t, bytes + t.slots() + std::size_t{i} * t.stride());
        zero_range(bytes, t.slots() + std::size_t{length} * t.stride(), t.size());
        return;
    }
    default:
        return;
    }
}

// A key looked up in a set or dict field: its canonical bytes, whether it is one Python refuses or its
// encoder cannot write, and the slot of the equal key the field holds, or the field's length when it holds
// none.
struct bounded_lookup {
    std::uint32_t length = 0;
    std::unique_ptr<std::byte[]> key;
    bool refused = false;
    std::uint32_t at = 0;
};

// Looks key up in field, of type t of the given kind: status::range for another kind, a type holding a kind
// this header does not know, a field or key of another size, status::corrupt for a length above the capacity,
// status::os when the copy of key cannot be allocated.
inline result<bounded_lookup> look_up(std::span<const std::byte> field, const type_view &t, std::uint8_t kind,
                                      std::span<const std::byte> key) noexcept {
    const type_view key_type = t.member(0);
    if (t.kind() != kind || t.holds_unknown() || field.size() != t.size() || key.size() != key_type.size())
        return unexpected(status::range);
    bounded_lookup out;
    out.length = load<std::uint32_t>(field, 0);
    if (out.length > t.capacity())
        return unexpected(status::corrupt);
    out.key.reset(new (std::nothrow) std::byte[key.size()]);
    if (!out.key)
        return unexpected(status::os);
    std::memcpy(out.key.get(), key.data(), key.size());
    out.refused = !well_formed(key_type, out.key.get());
    if (!out.refused) {
        zero_unused(key_type, out.key.get());
        out.refused = !canonical_key(key_type, out.key.get());
    }
    out.at = out.length;
    if (!out.refused)
        for (std::uint32_t i = 0; i < out.length && out.at == out.length; ++i)
            if (same_key(key_type, field.data() + t.slots() + std::size_t{i} * t.stride(), out.key.get()))
                out.at = i;
    return result<bounded_lookup>(std::move(out));
}

// Stores found.key, and value at the dict's value offset when it is not empty, in slot found.at, which is
// the slot after the last one used when the key is new.
inline void store_slot(std::span<std::byte> field, const type_view &t, const bounded_lookup &found,
                       std::span<const std::byte> value) noexcept {
    std::byte *slot = field.data() + t.slots() + std::size_t{found.at} * t.stride();
    std::memcpy(slot, found.key.get(), t.member(0).size());
    if (!value.empty())
        std::memcpy(slot + t.member_offset(1), value.data(), value.size());
    zero_slot(t, slot);
    if (found.at == found.length)
        put(field, 0, found.length + 1);
}

// Removes slot found.at, moving the later slots down and zeroing the slot that frees.
inline void erase_slot(std::span<std::byte> field, const type_view &t, const bounded_lookup &found) noexcept {
    std::byte *slot = field.data() + t.slots() + std::size_t{found.at} * t.stride();
    const std::size_t later = std::size_t{found.length - found.at - 1} * t.stride();
    std::memmove(slot, slot + t.stride(), later);
    std::memset(slot + later, 0, t.stride());
    put(field, 0, found.length - 1);
}

} // namespace detail

// The helpers below change or search the bytes of a set or dict field, its u32 length then its slots, as a
// caller holds them in its copy of a record or item; set or dict is the field's type. Each puts the element
// or key into the one form Python stores: padding and unused bytes zero, 0.0 for -0.0, the fold bit of a
// naive time or datetime 0. An element, key or value Python's encoder cannot write, such as a presence byte
// of 2 or a str longer than its capacity, counts as one Python refuses. A type of another kind, or a field,
// element, key or value of another size than the type gives, is status::range; a length above the capacity is
// status::corrupt; a copy of the element or key that cannot be allocated is status::os. A set or dict holding
// a kind this header does not know is status::range for every helper.

// Adds element when no equal element is stored; false when one is. status::range when the set is
// full or the element is one Python refuses: a NaN, a NaT, an aware time.
inline result<bool> set_add(std::span<std::byte> field, const type_view &set,
                            std::span<const std::byte> element) noexcept {
    result<detail::bounded_lookup> found = detail::look_up(field, set, kind_set, element);
    if (!found)
        return unexpected(found.error());
    if (found->refused || (found->at == found->length && found->length == set.capacity()))
        return unexpected(status::range);
    if (found->at != found->length)
        return false;
    detail::store_slot(field, set, *found, {});
    return true;
}

// Whether an element equal to element is stored; false for one Python refuses.
inline result<bool> set_contains(std::span<const std::byte> field, const type_view &set,
                                 std::span<const std::byte> element) noexcept {
    result<detail::bounded_lookup> found = detail::look_up(field, set, kind_set, element);
    if (!found)
        return unexpected(found.error());
    return found->at != found->length;
}

// Removes the element equal to element, moving the later ones down; false when none is stored.
inline result<bool> set_erase(std::span<std::byte> field, const type_view &set,
                              std::span<const std::byte> element) noexcept {
    result<detail::bounded_lookup> found = detail::look_up(field, set, kind_set, element);
    if (!found)
        return unexpected(found.error());
    if (found->at == found->length)
        return false;
    detail::erase_slot(field, set, *found);
    return true;
}

// Stores value under key, replacing the value of an equal key; dict order is insertion order.
// status::range when the dict is full or the key is one Python refuses.
inline result<void> dict_put(std::span<std::byte> field, const type_view &dict, std::span<const std::byte> key,
                             std::span<const std::byte> value) noexcept {
    if (value.size() != dict.member(1).size() || !detail::well_formed(dict.member(1), value.data()))
        return unexpected(status::range);
    result<detail::bounded_lookup> found = detail::look_up(field, dict, kind_dict, key);
    if (!found)
        return unexpected(found.error());
    if (found->refused || (found->at == found->length && found->length == dict.capacity()))
        return unexpected(status::range);
    detail::store_slot(field, dict, *found, value);
    return {};
}

// The slot holding a key equal to key, or nullopt when none does or Python refuses key.
inline result<std::optional<std::size_t>> dict_find(std::span<const std::byte> field, const type_view &dict,
                                                    std::span<const std::byte> key) noexcept {
    result<detail::bounded_lookup> found = detail::look_up(field, dict, kind_dict, key);
    if (!found)
        return unexpected(found.error());
    if (found->at == found->length)
        return std::optional<std::size_t>();
    return std::optional<std::size_t>(found->at);
}

// Removes the key equal to key and its value, moving the later slots down; false when none is stored.
inline result<bool> dict_erase(std::span<std::byte> field, const type_view &dict,
                               std::span<const std::byte> key) noexcept {
    result<detail::bounded_lookup> found = detail::look_up(field, dict, kind_dict, key);
    if (!found)
        return unexpected(found.error());
    if (found->at == found->length)
        return false;
    detail::erase_slot(field, dict, *found);
    return true;
}

} // namespace v4
} // namespace sharedbox

#endif
