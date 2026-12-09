// Builds description tables byte by byte, for tests that need valid and forged ones.
#pragma once

#include <sharedbox/sharedbox.hpp>

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <optional>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

// A kind this header does not know, below the described kinds, as a newer sharedbox might write one.
inline constexpr std::uint8_t unknown_kind = 30;
// A kind this header does not know among the described kinds, whose description is never read.
inline constexpr std::uint8_t unknown_described_kind = 80;

// The stored entry of a fixed or prefixed kind at offset: low is its size or capacity, which gives its span. A
// described kind takes low as its description's offset and leaves its span 0, for parse_filling or
// table_builder::span to fill in; a kind this header does not know takes low as its size, at the alignment
// 2 ** align_log2.
inline sharedbox::stored_field entry_of(std::uint8_t kind, std::uint32_t low, std::uint32_t offset = 0,
                                        std::uint8_t align_log2 = 0) {
    using namespace sharedbox::detail;
    if (!kind_known(kind))
        return {offset, low, kind, align_log2, 0, 0};
    if (described(kind))
        return {offset, 0, kind, 0, 0, low};
    if (prefixed(kind))
        return {offset, static_cast<std::uint32_t>(round_up(4 + std::uint64_t{low}, 4)), kind, 2, 0, low};
    return {offset, low, kind, static_cast<std::uint8_t>(std::countr_zero(kind_alignment(kind))), 0, 0};
}

struct table_builder {
    std::vector<std::byte> bytes;
    // Where each entry written with entry() starts, so span() can fill in the spans of described kinds.
    std::vector<std::size_t> entries;

    template <class T> void put(const T &value) {
        const auto *p = reinterpret_cast<const std::byte *>(&value);
        bytes.insert(bytes.end(), p, p + sizeof value);
    }
    // Starts a description and returns its offset.
    std::uint32_t head(std::uint8_t kind, std::uint16_t count, std::uint32_t size, std::uint8_t flags = 0) {
        const auto at = static_cast<std::uint32_t>(bytes.size());
        put(sharedbox::type_head{kind, flags, count, size});
        return at;
    }
    // The capacity of a list, set or dict, padded to 8 bytes.
    void capacity(std::uint32_t elements) {
        put(elements);
        put(std::uint32_t{0});
    }
    void name(std::string_view text) {
        put(static_cast<std::uint16_t>(text.size()));
        for (const char c : text)
            bytes.push_back(static_cast<std::byte>(c));
    }
    // Writes an entry, as entry_of gives it, and returns where it starts. The span of a described kind is filled
    // in by span(), from the description at extra once that is written.
    std::size_t entry(std::uint32_t offset, std::uint8_t kind, std::uint32_t low, std::uint8_t align_log2 = 0) {
        const std::size_t at = bytes.size();
        entries.push_back(at);
        put(entry_of(kind, low, offset, align_log2));
        return at;
    }
    void pad() {
        while (bytes.size() % 8 != 0)
            bytes.push_back(std::byte{0});
    }
    // Overwrites the u32 at offset, such as a head's size.
    void patch(std::size_t offset, std::uint32_t value) {
        std::memcpy(bytes.data() + offset, &value, sizeof value);
    }
    // Sets the extra of the entry at entry_at, such as the offset of a description written after it.
    void patch_extra(std::size_t entry_at, std::uint32_t value) {
        patch(entry_at + offsetof(sharedbox::stored_field, extra), value);
    }
    void patch_kind(std::size_t entry_at, std::uint8_t kind) {
        bytes[entry_at + offsetof(sharedbox::stored_field, kind)] = std::byte{kind};
    }
    // The table with the span of each described entry set from its description: the head's size, and the
    // alignment its kind and its members give. Entries are filled from the last, so the entries inside a
    // description are filled before the entry that points at it.
    std::span<const std::byte> span() const {
        filled = bytes;
        std::vector<std::size_t> order = entries;
        std::sort(order.begin(), order.end(), std::greater<>());
        for (const std::size_t at : order) {
            sharedbox::stored_field e;
            std::memcpy(&e, filled.data() + at, sizeof e);
            if (!sharedbox::detail::described(e.kind) || !sharedbox::detail::kind_known(e.kind) ||
                std::uint64_t{e.extra} + 8 > filled.size())
                continue;
            sharedbox::type_head h;
            std::memcpy(&h, filled.data() + e.extra, sizeof h);
            e.size = h.size;
            e.align_log2 = align_log2_at(e.extra, h);
            std::memcpy(filled.data() + at, &e, sizeof e);
        }
        return filled;
    }

private:
    std::uint8_t align_log2_at(std::uint32_t at, const sharedbox::type_head &h) const {
        using namespace sharedbox;
        std::uint8_t a = 0;
        std::size_t members = std::size_t{at} + 8;
        switch (h.kind) {
        case kind_enum:
        case kind_literal:
            return 1;
        case kind_flag:
            return 3;
        case kind_array:
        case kind_max_array:
            return 6;
        case kind_timed:
            a = 3;
            break;
        case kind_attr:
            a = 3;
            members += 8;
            break;
        case kind_list:
        case kind_set:
        case kind_dict:
            a = 2;
            members += 8;
            break;
        default:
            break;
        }
        for (std::size_t i = 0; i < h.count && members + 16 * i + 16 <= filled.size(); ++i)
            a = (std::max)(a, static_cast<std::uint8_t>(filled[members + 16 * i + 9]));
        return a;
    }
    mutable std::vector<std::byte> filled;
};

// A max_array description of uint16 at most 2048 x 2048, or of the given dimensions and head size.
inline void max_array(table_builder &t, std::vector<std::uint64_t> dims = {2048, 2048}, std::uint32_t size = 0,
                      std::uint8_t reserved = 0) {
    std::uint64_t data = 2;
    for (const std::uint64_t d : dims)
        data *= d;
    t.head(sharedbox::kind_max_array, 0,
           size != 0 ? size : static_cast<std::uint32_t>(sharedbox::detail::round_up(64 + data, 64)));
    t.put(sharedbox::dl_dtype{1, 16, 1});
    t.put(static_cast<std::uint8_t>(dims.size()));
    t.put(reserved);
    t.put(std::uint16_t{0});
    for (const std::uint64_t d : dims)
        t.put(d);
}

// kind, holding a max_array of uint16 at most 2048 x 2048 as its one member.
inline table_builder around_max_array(std::uint8_t kind) {
    table_builder t;
    const std::uint32_t data = 64 + 2048 * 2048 * 2;
    // A record or tuple member starts at 0; an optional's follows its presence byte and a list's element its
    // count, each padded to the alignment of 64.
    const bool first = kind == sharedbox::kind_record || kind == sharedbox::kind_tuple;
    t.head(kind, 1, first ? data : 64 + data);
    if (kind == sharedbox::kind_list)
        t.capacity(1);
    const std::size_t entry = t.entry(first ? 0 : 64, sharedbox::kind_max_array, 0);
    if (kind == sharedbox::kind_record)
        t.name("a");
    t.pad();
    const auto at = static_cast<std::uint32_t>(t.bytes.size());
    max_array(t);
    t.patch_extra(entry, at);
    return t;
}

// A timed description (kind 77) around one member entry at member_offset. The head size is the one the
// layout gives for a member of the stated size and alignment, unless size is not 0.
inline table_builder timed(std::uint8_t member_kind, std::uint32_t member_low, std::uint32_t size = 0,
                           std::uint16_t count = 1, std::uint32_t member_offset = 0) {
    table_builder t;
    const std::uint32_t alignment = (std::max)(sharedbox::detail::kind_alignment(member_kind), 8u);
    const std::uint64_t exact =
        sharedbox::detail::round_up(sharedbox::detail::round_up(member_low, 8) + 8, alignment);
    t.head(sharedbox::kind_timed, count, size != 0 ? size : static_cast<std::uint32_t>(exact));
    for (std::uint16_t i = 0; i < count; ++i)
        t.entry(member_offset, member_kind, member_low);
    return t;
}

// Appends a timed description around a described member: a record of one uint8 for kind_record, or a
// max_array as max_array() builds it for kind_max_array.
inline void timed_around(table_builder &t, std::uint8_t kind) {
    const bool record = kind == sharedbox::kind_record;
    const std::uint32_t member = record ? 1 : 64 + 2048 * 2048 * 2;
    const std::uint32_t alignment = record ? 8 : 64;
    t.head(sharedbox::kind_timed, 1,
           static_cast<std::uint32_t>(
               sharedbox::detail::round_up(sharedbox::detail::round_up(member, 8) + 8, alignment)));
    const std::size_t entry = t.entry(0, kind, 0);
    const auto at = static_cast<std::uint32_t>(t.bytes.size());
    if (record) {
        t.head(sharedbox::kind_record, 1, member);
        t.entry(0, sharedbox::kind_uint8, 1);
        t.name("a");
        t.pad();
    } else {
        max_array(t);
    }
    t.patch_extra(entry, at);
}

// An attr description (kind 76) of an optional value type T and fixed-kind arguments, each a kind and a
// capacity, with the offsets and the size the layout gives for the flags. A test forges one by patching the
// bytes: the head size at 4, the argument count at 8, entry i at 16 + 16 * i, which is T first when there is
// one and then the arguments.
inline table_builder attr(std::optional<std::pair<std::uint8_t, std::uint32_t>> value,
                          std::vector<std::pair<std::uint8_t, std::uint32_t>> arguments, std::uint8_t flags) {
    using sharedbox::detail::kind_alignment;
    using sharedbox::detail::prefixed;
    using sharedbox::detail::round_up;
    using member = std::pair<std::uint8_t, std::uint32_t>;
    const auto size_of = [](const member &m) { return prefixed(m.first) ? 4u + m.second : m.second; };
    const auto alignment_of = [](const member &m) -> std::uint64_t {
        return prefixed(m.first) ? 4u : kind_alignment(m.first);
    };
    const bool settable = (flags & sharedbox::attr_settable) != 0;
    const bool request = (flags & sharedbox::attr_request) != 0;
    const std::uint64_t value_alignment = value ? (std::max<std::uint64_t>)(8, alignment_of(*value)) : 8;
    std::uint64_t field_alignment = value_alignment, end = 48;
    std::vector<std::uint32_t> offsets;
    for (const member &argument : arguments) {
        offsets.push_back(static_cast<std::uint32_t>(round_up(end, alignment_of(argument))));
        end = offsets.back() + size_of(argument);
        field_alignment = (std::max)(field_alignment, alignment_of(argument));
    }
    std::uint64_t request_end = 0;
    if (request) {
        const std::uint64_t result_at = value ? round_up(272, alignment_of(*value)) : 272;
        request_end = round_up(end, value_alignment) +
                      4 * round_up(result_at + (value ? size_of(*value) : 0), value_alignment);
    }
    std::uint64_t value_offset = 0, last_end = request_end;
    if (value) {
        value_offset = round_up(round_up(request_end, value_alignment) + 8, alignment_of(*value));
        last_end = value_offset + round_up(size_of(*value), 8) + 8;
        if (settable)
            last_end = round_up(last_end, alignment_of(*value)) + size_of(*value);
    }
    table_builder t;
    t.head(sharedbox::kind_attr, static_cast<std::uint16_t>(arguments.size() + (value ? 1 : 0)),
           static_cast<std::uint32_t>(round_up(last_end, field_alignment)), flags);
    t.put(static_cast<std::uint16_t>(arguments.size()));
    t.pad();
    if (value)
        t.entry(static_cast<std::uint32_t>(value_offset), value->first, value->second);
    for (std::size_t i = 0; i < arguments.size(); ++i)
        t.entry(offsets[i], arguments[i].first, arguments[i].second);
    return t;
}
