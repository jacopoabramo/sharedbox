#include "keys.hpp"

#include <algorithm>
#include <bit>
#include <cstring>
#include <functional>
#include <string_view>

#include "types.hpp"

namespace sharedbox {
namespace {

/// A table entry holding no slot.
constexpr std::uint64_t empty_entry = ~std::uint64_t{0};
constexpr std::uint64_t tag_bits = 0xffffffff00000000;

std::uint32_t tag_of(std::uint64_t hash) { return static_cast<std::uint32_t>(hash >> 32); }

} // namespace

KeyedStore::KeyedStore(nb::object types, const detail::type_ref &node, std::string label,
                       std::span<const std::byte> stored, std::unique_ptr<std::byte[]> *owned)
    : SlotStore(std::move(types), node, std::move(label), stored, owned), checked_(count_ == 0),
      plan_(&codec().key_plan(node_)), key_size_(plan_->size),
      value_offset_(node_.kind == kind_dict ? codec().member_offset(node_, 1) : 0) {}

bool KeyedStore::encode_key(nb::handle value, std::byte *out, bool quiet) const {
    std::memset(out, 0, stride_);
    if (!quiet) {
        codec().encode_element(node_, value.ptr(), out, label_);
        if (const char *refused = detail::canonical(*plan_, out))
            raise(PyExc_ValueError, label_ + " " + refused);
        return true;
    }
    try {
        codec().encode_element(node_, value.ptr(), out, label_);
    } catch (nb::python_error &error) {
        if (!error.matches(PyExc_TypeError) && !error.matches(PyExc_ValueError) &&
            !error.matches(PyExc_OverflowError))
            throw;
        return false;
    }
    return detail::canonical(*plan_, out) == nullptr;
}

std::uint64_t KeyedStore::hash_of(const std::byte *key, std::byte *scratch) const {
    const std::byte *hashed = key;
    if (!plan_->mask.empty()) {
        for (std::uint32_t i = 0; i < key_size_; ++i)
            scratch[i] = key[i] & plan_->mask[i];
        hashed = scratch;
    }
    return std::hash<std::string_view>{}(std::string_view(reinterpret_cast<const char *>(hashed), key_size_));
}

std::uint32_t KeyedStore::find(const std::byte *key) {
    if (count_ <= scan_limit) {
        for (std::uint32_t i = 0; i < count_; ++i)
            if (detail::same(*plan_, slot(i), key))
                return i;
        return no_slot;
    }
    if (!index_.built)
        build();
    SlotBuffer scratch(key_size_);
    const std::uint32_t tag = tag_of(hash_of(key, scratch.data()));
    for (std::uint32_t p = tag & index_.mask;; p = (p + 1) & index_.mask) {
        const std::uint64_t entry = index_.table[p];
        if (entry == empty_entry)
            return no_slot;
        const auto at = static_cast<std::uint32_t>(entry);
        if (tag_of(entry) == tag && detail::same(*plan_, slot(at), key))
            return at;
    }
}

std::uint32_t KeyedStore::scan(const std::byte *key, std::uint32_t end) const {
    if (plan_->mask.empty() && key_size_ == 8 && stride_ == 8) {
        std::uint64_t wanted;
        std::memcpy(&wanted, key, sizeof wanted);
        const std::byte *first = slot(0);
        constexpr std::uint32_t block = 32;
        while (end > 0) {
            const std::uint32_t start = end > block ? end - block : 0;
            // Bit 63 of (x - 1) & ~x is set only when x is 0. It takes a subtraction and bit operations, which
            // SSE2 has for 64-bit lanes where it has no 64-bit compare, so GCC and MSVC turn the loop into SIMD
            // instructions; only a block holding key is searched one slot at a time.
            std::uint64_t any = 0;
            for (std::uint32_t i = start; i < end; ++i) {
                std::uint64_t stored;
                std::memcpy(&stored, first + 8 * std::size_t{i}, sizeof stored);
                const std::uint64_t x = stored ^ wanted;
                any |= (x - 1) & ~x;
            }
            if (any >> 63)
                for (std::uint32_t i = end; i-- > start;)
                    if (std::memcmp(first + 8 * std::size_t{i}, key, 8) == 0)
                        return i;
            end = start;
        }
        return no_slot;
    }
    for (std::uint32_t at = end; at-- > 0;)
        if (detail::same(*plan_, slot(at), key))
            return at;
    return no_slot;
}

std::uint32_t KeyedStore::lookup(const std::byte *key) {
    if (checked_ || scans_ == scans_before_index) {
        ensure_checked();
        return find(key);
    }
    codec();
    // The first scan checks every slot, as ensure_checked would, so a refused key raises whichever slot holds
    // it; the count goes up only after, so a refused value raises again on its next lookup.
    if (scans_ == 0 && !plan_->checks.empty())
        for (std::uint32_t at = 0; at < count_; ++at)
            if (detail::canonical(*plan_, slot(at)) != nullptr)
                corrupt(label_);
    ++scans_;
    return scan(key, count_);
}

bool KeyedStore::remove_key(const std::byte *key) {
    const bool scanning = !checked_ && scans_ < scans_before_index;
    std::uint32_t at = lookup(key);
    if (at == no_slot)
        return false;
    remove_moving_last(at);
    // scan found the last copy, and the slot moved into at was after it, so earlier slots hold any other.
    if (scanning)
        while ((at = scan(key, at)) != no_slot)
            remove_moving_last(at);
    return true;
}

void KeyedStore::allocate(std::uint32_t keys) {
    const std::uint32_t size = std::bit_ceil(std::max<std::uint32_t>(2 * keys, 2));
    index_.table.reset(new std::uint64_t[size]);
    std::fill_n(index_.table.get(), size, empty_entry);
    index_.mask = size - 1;
    index_.built = true;
}

void KeyedStore::build() {
    allocate(count_);
    SlotBuffer scratch(key_size_);
    for (std::uint32_t at = 0; at < count_; ++at)
        place(at, hash_of(slot(at), scratch.data()));
}

void KeyedStore::place(std::uint32_t at, std::uint64_t hash) {
    // An entry's position comes from the hash bits it keeps, so erase finds an entry's first position without
    // hashing its key again.
    std::uint32_t p = tag_of(hash) & index_.mask;
    while (index_.table[p] != empty_entry)
        p = (p + 1) & index_.mask;
    index_.table[p] = (hash & tag_bits) | at;
}

void KeyedStore::insert(std::uint32_t at, std::uint64_t hash) {
    if (2 * std::size_t{count_} > std::size_t{index_.mask} + 1)
        return build();
    place(at, hash);
}

std::uint32_t KeyedStore::entry_of(std::uint32_t at, std::byte *scratch) const {
    std::uint32_t p = tag_of(hash_of(slot(at), scratch)) & index_.mask;
    while (static_cast<std::uint32_t>(index_.table[p]) != at)
        p = (p + 1) & index_.mask;
    return p;
}

void KeyedStore::erase(std::uint32_t p) {
    std::uint64_t *table = index_.table.get();
    const std::uint32_t mask = index_.mask;
    for (std::uint32_t j = (p + 1) & mask; table[j] != empty_entry; j = (j + 1) & mask) {
        // The entry at j stays when its first position lies after p, up to j, since its probe never passes
        // p; otherwise it moves back into p, so the gap never cuts its probe short.
        const std::uint32_t first = tag_of(table[j]) & mask;
        if (((j - first) & mask) >= ((j - p) & mask)) {
            table[p] = table[j];
            p = j;
        }
    }
    table[p] = empty_entry;
}

void KeyedStore::append_slot(const std::byte *encoded) {
    splice(count_, count_, encoded, 1);
    if (!index_.built)
        return;
    SlotBuffer scratch(key_size_);
    insert(count_ - 1, hash_of(slot(count_ - 1), scratch.data()));
}

void KeyedStore::remove_moving_last(std::uint32_t at) {
    const std::uint32_t last = count_ - 1;
    if (index_.built) {
        SlotBuffer scratch(key_size_);
        erase(entry_of(at, scratch.data()));
        if (at != last) {
            std::uint64_t &moved = index_.table[entry_of(last, scratch.data())];
            moved = (moved & tag_bits) | at;
        }
    }
    if (at != last)
        std::memcpy(slot(at), slot(last), stride_);
    set_count(last);
}

void KeyedStore::forget() { index_ = KeyIndex{}; }

void KeyedStore::ensure_checked() {
    // Raises for a value the collector cleared, whose plan_ points into the Types it no longer holds.
    codec();
    if (checked_)
        return;
    // Every key is checked before any slot moves, so a refused one leaves the count as it was.
    for (std::uint32_t at = 0; at < count_; ++at)
        if (detail::canonical(*plan_, slot(at)) != nullptr)
            corrupt(label_);
    const std::uint32_t stored = count_;
    forget();
    set_count(0);
    // Sized once for every stored key, so the index is not rebuilt each time the kept keys double.
    if (stored > scan_limit)
        allocate(stored);
    SlotBuffer scratch(key_size_);
    for (std::uint32_t at = 0; at < stored; ++at) {
        std::byte *key = slot(at);
        if (const std::uint32_t first = find(key); first != no_slot) {
            if (value_offset_ != 0)
                std::memcpy(slot(first) + value_offset_, key + value_offset_, stride_ - value_offset_);
            continue;
        }
        const std::uint32_t kept = count_;
        if (kept != at)
            std::memcpy(slot(kept), key, stride_);
        set_count(kept + 1);
        if (index_.built)
            insert(kept, hash_of(slot(kept), scratch.data()));
    }
    checked_ = true;
}

} // namespace sharedbox
