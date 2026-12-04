// stream.hpp: the stream segment, a ring that one sender writes and readers copy out of.
#ifndef SHAREDBOX_STREAM_HPP
#define SHAREDBOX_STREAM_HPP

#include <sharedbox/core.hpp>

namespace sharedbox {
inline namespace v4 {

inline constexpr std::uint32_t stream_header_size = 256;
inline constexpr std::uint64_t min_stream_capacity = 2;
// Each reader and the sender hold one waiter slot.
inline constexpr std::uint32_t max_stream_readers = max_waiter_slots - 1;
// The slots end at or below this, so no sum of offsets and sizes overflows.
inline constexpr std::uint64_t max_stream_size = std::uint64_t{1} << 46;

// How long a wait lasts before it checks whether the processes it waits for still run.
inline constexpr double liveness_delay = 0.1;

// A send or receive waiting for the other end checks this many times before it sleeps: an end that sleeps
// on every item makes the other pay a wake call per item.
inline constexpr unsigned spin_before_sleep = 1000;

enum class read_mode : std::uint32_t { lossless = 1, lossy = 2, latest = 3 };
enum class start_at { newest, oldest };
// What a send does once its timeout passes while a lossless reader is a full ring behind: give up with
// status::timeout, or release the readers that hold it back and send.
enum class on_full { wait, release };

// A stream's header: the common line 0; line 1, written once by the creator; line 2, which the sender
// changes (and readers_epoch, which readers change); line 3, which readers change. sender holds a
// detail::owner_word, and sender_start and sender_pidns are its owner's stamps, as in a waiter slot; the
// word's state is ended once the stream has ended. Lossless readers below release_floor no longer hold the
// sender back; only the sender stores it, and it only grows. The offsets of the reader table, the slots and
// the types are not stored: stream_shape_of computes them.
struct stream_header {
    common_header common;
    std::uint64_t capacity;
    std::uint64_t slot_size;
    // The item's entry, as a box's field table holds one, at offset 0.
    stored_field item;
    std::uint8_t reserved1[8];
    std::uint32_t types_size;
    std::uint32_t reserved2;
    std::uint32_t max_readers;
    // Bytes of the metadata area, 0 for none.
    std::uint32_t metadata_size;
    // Where the area starts, a multiple of 64; 0 for none.
    std::uint64_t metadata;
    std::uint64_t write_pos;
    std::uint64_t sender_start;
    std::uint64_t sender_pidns;
    std::uint64_t sender;
    std::uint32_t data_word;
    std::uint32_t readers_epoch;
    std::uint32_t space_waiting;
    std::uint8_t reserved3a[4];
    std::uint64_t release_floor;
    // The newest version of the metadata, 0 for none; an add changes it.
    std::uint64_t metadata_head;
    std::uint32_t space_word;
    std::uint32_t lossless_readers;
    std::uint32_t data_waiting;
    std::uint8_t reserved4[52];
};

// One line of the reader table. owner holds a detail::owner_word, and start and pidns are its owner's
// stamps, as in a waiter slot. mode holds a detail::guard_word of the owner's generation and its read_mode,
// 0 until the entry has a position.
struct reader_entry {
    std::uint64_t position;
    std::uint64_t owner;
    std::uint64_t start;
    std::uint64_t pidns;
    std::uint32_t mode;
    std::uint8_t reserved[28];
};

static_assert(std::is_standard_layout_v<stream_header> && std::is_trivially_copyable_v<stream_header>);
static_assert(std::is_standard_layout_v<reader_entry> && std::is_trivially_copyable_v<reader_entry>);
static_assert(sizeof(stream_header) == stream_header_size && alignof(stream_header) == 8);
static_assert(offsetof(stream_header, common) == 0 && offsetof(stream_header, capacity) == 64 &&
              offsetof(stream_header, slot_size) == 72 && offsetof(stream_header, item) == 80 &&
              offsetof(stream_header, reserved1) == 96 && offsetof(stream_header, types_size) == 104 &&
              offsetof(stream_header, reserved2) == 108 && offsetof(stream_header, max_readers) == 112 &&
              offsetof(stream_header, metadata_size) == 116 && offsetof(stream_header, metadata) == 120);
static_assert(offsetof(stream_header, write_pos) == 128 && offsetof(stream_header, sender_start) == 136 &&
              offsetof(stream_header, sender_pidns) == 144 && offsetof(stream_header, sender) == 152 &&
              offsetof(stream_header, data_word) == 160 && offsetof(stream_header, readers_epoch) == 164 &&
              offsetof(stream_header, space_waiting) == 168 && offsetof(stream_header, release_floor) == 176 &&
              offsetof(stream_header, metadata_head) == 184);
static_assert(offsetof(stream_header, space_word) == 192 && offsetof(stream_header, lossless_readers) == 196 &&
              offsetof(stream_header, data_waiting) == 200 && offsetof(stream_header, reserved4) == 204);
static_assert(sizeof(reader_entry) == 64 && alignof(reader_entry) == 8);
static_assert(offsetof(reader_entry, position) == 0 && offsetof(reader_entry, owner) == 8 &&
              offsetof(reader_entry, start) == 16 && offsetof(reader_entry, pidns) == 24 &&
              offsetof(reader_entry, mode) == 32 && offsetof(reader_entry, reserved) == 36);
static_assert(offsetof(stream_header, write_pos) % detail::align64 == 0 &&
              offsetof(stream_header, sender_start) % detail::align64 == 0 &&
              offsetof(stream_header, sender_pidns) % detail::align64 == 0 &&
              offsetof(stream_header, sender) % detail::align64 == 0 &&
              offsetof(stream_header, release_floor) % detail::align64 == 0 &&
              offsetof(stream_header, metadata) % detail::align64 == 0 &&
              offsetof(stream_header, metadata_head) % detail::align64 == 0);
static_assert(offsetof(stream_header, data_word) % detail::align32 == 0 &&
              offsetof(stream_header, readers_epoch) % detail::align32 == 0 &&
              offsetof(stream_header, space_waiting) % detail::align32 == 0 &&
              offsetof(stream_header, space_word) % detail::align32 == 0 &&
              offsetof(stream_header, lossless_readers) % detail::align32 == 0 &&
              offsetof(stream_header, data_waiting) % detail::align32 == 0);
static_assert(offsetof(reader_entry, position) % detail::align64 == 0 &&
              offsetof(reader_entry, owner) % detail::align64 == 0 &&
              offsetof(reader_entry, start) % detail::align64 == 0 &&
              offsetof(reader_entry, pidns) % detail::align64 == 0 &&
              offsetof(reader_entry, mode) % detail::align32 == 0);

namespace detail {

// Where an item starts in its slot: after the slot's seq, at the item's own alignment.
inline std::uint64_t item_start(std::uint32_t alignment) noexcept {
    return round_up(sizeof(std::uint64_t), alignment);
}

// The offsets and mapping size of a stream of this shape. The header stores none of them: create and open
// both compute them here.
struct stream_shape {
    std::uint64_t readers = 0;
    std::uint64_t waiters = 0;
    std::uint64_t slots = 0;
    std::uint64_t types = 0;
    std::uint64_t size = 0;
};

// False when the slots would pass max_stream_size; max_readers must be at most
// max_stream_readers and types_size at most max_types_size.
inline bool stream_shape_of(std::uint64_t capacity, std::uint64_t slot_size, std::uint32_t max_readers,
                            std::uint32_t types_size, stream_shape &out) noexcept {
    out.readers = stream_header_size;
    out.waiters = out.readers + std::uint64_t{max_readers} * sizeof(reader_entry);
    out.slots = round_up(out.waiters + (std::uint64_t{max_readers} + 1) * sizeof(waiter_slot), 64);
    if (slot_size == 0 || capacity > (max_stream_size - out.slots) / slot_size)
        return false;
    out.types = out.slots + capacity * slot_size;
    out.size = round_up(out.types + types_size, page_size);
    return true;
}

struct stream_layout {
    static constexpr std::uint64_t magic = stream_magic;
    using header_type = stream_header;
    // Lines 0 and 1. Lines 2 and 3 change while the stream is open, so the copy leaves them zero.
    static stream_header copy_header(const void *base) noexcept {
        stream_header h{};
        std::memcpy(&h, base, offsetof(stream_header, write_pos));
        return h;
    }
    // Line 1 of the copied header, after its line 0 passed the core checks. The metadata area is checked
    // against the offsets stream_shape_of computes.
    static status check_geometry(const stream_header &h, std::uint64_t mapped) noexcept {
        if (h.capacity < min_stream_capacity || h.max_readers == 0 || h.max_readers > max_stream_readers ||
            h.common.waiter_slots != h.max_readers + 1 || h.slot_size < 64 || h.slot_size % 64 != 0 ||
            h.types_size % 8 != 0 || h.types_size > max_types_size)
            return status::corrupt;
        stream_shape shape;
        if (!stream_shape_of(h.capacity, h.slot_size, h.max_readers, h.types_size, shape))
            return status::corrupt;
        if (h.metadata == 0)
            return h.metadata_size == 0 && shape.size <= mapped ? status::ok : status::corrupt;
        const bool placed = h.metadata % align64 == 0 && h.metadata >= shape.types + h.types_size &&
                            h.metadata <= mapped && h.metadata_size >= sizeof(metadata_line) &&
                            h.metadata_size <= mapped - h.metadata;
        if (!placed || round_up(h.metadata + h.metadata_size, page_size) > mapped)
            return status::corrupt;
        return status::ok;
    }
};
static_assert(segment_layout<stream_layout>);

// What a stream object keeps: the checked copy of line 1 and the item type, pointers into the mapping,
// and the waiter table.
struct stream_state {
    char name[name_max + 1] = {};
    stream_header *hdr = nullptr;
    reader_entry *readers = nullptr;
    std::byte *slots = nullptr;
    std::uint64_t capacity = 0;
    std::uint64_t slot_size = 0;
    std::uint64_t item_offset = 0;
    std::uint64_t item_size = 0;
    std::uint64_t size = 0;
    std::uint64_t schema_hash = 0;
    std::uint64_t create_id = 0;
    std::uint32_t max_readers = 0;
    // The segment's checked format version, the minor no higher than this header's.
    std::uint16_t layout_major = 0;
    std::uint16_t layout_minor = 0;
    // Whether the item is, or holds, a timed value.
    bool stamps = false;
    // Whether the item is, or holds, a kind this header does not know: readers receive its bytes, and
    // sender() refuses it.
    bool opaque = false;
    // The metadata area, nullptr for none, and the copy of its first line that open checked.
    std::byte *metadata = nullptr;
    metadata_line metadata_first{};
    type_table types;
    os_mapping map;
    waiter_table waiters;
    // The handle of another build that keeps the segment mapped, for a stream made by from_capsule; map is
    // empty then.
    sbx_handle foreign{};

    ~stream_state() {
        // Before map, or foreign's release, unmaps the segment the slots live in.
        if (waiters.slots != nullptr)
            release_owned_slots(waiters);
        if (foreign.release != nullptr)
            foreign.release(&foreign);
    }
};

// A state for a stream with that many waiter slots, or nullptr when memory runs out.
inline std::unique_ptr<stream_state> make_stream_state(std::string_view name,
                                                       std::uint16_t waiter_slots) noexcept {
    std::unique_ptr<stream_state> s(new (std::nothrow) stream_state);
    if (s == nullptr)
        return nullptr;
#ifdef _WIN32
    s->waiters.events.reset(new (std::nothrow) std::atomic<HANDLE>[waiter_slots]());
    if (s->waiters.events == nullptr)
        return nullptr;
    s->waiters.name = s->name;
#else
    static_cast<void>(waiter_slots);
#endif
    std::memcpy(s->name, name.data(), name.size());
    return s;
}

// Checks the item type of h, which passed the geometry check, and points s into the segment at segment,
// which s.map or s.foreign keeps mapped. status::corrupt for a slot size that does not fit the item.
inline status bind_stream(stream_state &s, void *segment, const stream_header &h) noexcept {
    auto *base = static_cast<std::byte *>(segment);
    const std::byte *bytes = base;
    stream_shape shape;
    if (h.item.offset != 0 || !stream_shape_of(h.capacity, h.slot_size, h.max_readers, h.types_size, shape))
        return status::corrupt;
    if (const status rc = s.types.parse({bytes + shape.types, h.types_size}, {&h.item, 1}); rc != status::ok)
        return rc;
    const type_ref &item = s.types.field(0);
    if (item.kind == kind_attr || round_up(item_start(item.alignment) + item.size, 64) != h.slot_size)
        return status::corrupt;
    metadata_line line{};
    if (h.metadata != 0) {
        line = copy_metadata_line(bytes + h.metadata);
        if (!metadata_geometry_ok(line, h.metadata_size))
            return status::corrupt;
    }
    s.metadata = h.metadata == 0 ? nullptr : base + h.metadata;
    s.metadata_first = line;
    s.hdr = reinterpret_cast<stream_header *>(base);
    s.readers = reinterpret_cast<reader_entry *>(base + shape.readers);
    s.slots = base + shape.slots;
    s.capacity = h.capacity;
    s.slot_size = h.slot_size;
    s.item_offset = item_start(item.alignment);
    s.item_size = item.size;
    s.stamps = item.node != no_node && s.types.node(item.node).timed;
    s.opaque = !kind_known(item.kind) || (item.node != no_node && s.types.node(item.node).holds_unknown);
    s.size = h.common.size;
    s.schema_hash = h.common.schema_hash;
    s.create_id = h.common.create_id;
    s.max_readers = h.max_readers;
    s.layout_major = h.common.layout_major;
    s.layout_minor = h.common.layout_minor < layout_minor ? h.common.layout_minor : layout_minor;
    s.waiters.slots = reinterpret_cast<waiter_slot *>(base + shape.waiters);
    s.waiters.base = base;
    s.waiters.sleeper_counts = {offsetof(stream_header, data_waiting), offsetof(stream_header, space_waiting)};
    s.waiters.count = h.common.waiter_slots;
    return status::ok;
}

inline owned_record entry_record(reader_entry &e) noexcept { return {e.owner, e.start, e.pidns}; }

// Step 1 of the free of entry e: changes mode from a guard word of generation gen to 0 and returns
// lossless_readers when that mode was lossless; nullptr otherwise, as when mode holds no guard of gen.
inline std::uint32_t *take_back_mode(stream_header &h, reader_entry &e, std::uint32_t gen) noexcept {
    std::uint32_t seen = atomic(e.mode).load(std::memory_order_seq_cst);
    const guard_word guard = guard_word::from_bits(seen);
    if (guard.gen() != gen ||
        !atomic(e.mode).compare_exchange_strong(seen, 0, std::memory_order_seq_cst, std::memory_order_relaxed))
        return nullptr;
    return guard.value() == static_cast<std::uint8_t>(read_mode::lossless) ? &h.lossless_readers : nullptr;
}

// Runs the steps of the free of entry e, which is in freeing.
template <class Hook = no_stop>
void finish_entry_free(stream_header &h, reader_entry &e, owner_word freeing, Hook hook = {}) noexcept {
    finish_free(
        entry_record(e), freeing, [&](std::uint32_t gen) noexcept { return take_back_mode(h, e, gen); },
        owner_state::free, hook);
}

// Frees entry e, whose owner word was seen as w, unless the word changed since; whether the free began.
inline bool free_entry(stream_header &h, reader_entry &e, owner_word w) noexcept {
    if (!begin_free(entry_record(e), w))
        return false;
    finish_entry_free(h, e, owner_word::pack(w.pid(), w.gen(), owner_state::freeing));
    return true;
}

// Counts a lossless reader in lossless_readers, then stores mode as entry e's guard word for claimed, the word
// of the claim whose owned form the entry must still hold; false, with the count taken back, when the entry
// left that claim first, as when a scan judged the claimer dead and freed it. The count comes first so that
// a claimer killed in between leaves it too high, never too low.
inline bool store_mode(stream_header &h, reader_entry &e, owner_word claimed, read_mode mode) noexcept {
    const std::uint64_t owned = owner_word::pack(claimed.pid(), claimed.gen(), owner_state::owned).bits();
    const std::uint32_t guard = guard_word::pack(claimed.gen(), static_cast<std::uint8_t>(mode)).bits();
    std::uint32_t *count = mode == read_mode::lossless ? &h.lossless_readers : nullptr;
    if (count != nullptr)
        atomic(*count).fetch_add(1, std::memory_order_seq_cst);
    // The compare-and-swap replaces only the value read while the entry is this claim's, so a late store
    // never overwrites the guard word of the entry's next owner; a guard a killed owner left is replaced.
    std::uint32_t seen = atomic(e.mode).load(std::memory_order_seq_cst);
    while (atomic(e.owner).load(std::memory_order_seq_cst) == owned) {
        if (!atomic(e.mode).compare_exchange_weak(seen, guard, std::memory_order_seq_cst,
                                                  std::memory_order_seq_cst))
            continue;
        if (atomic(e.owner).load(std::memory_order_seq_cst) == owned)
            return true;
        // Freed after the check: whoever takes the guard word back subtracts what it counted.
        count = take_back_mode(h, e, claimed.gen());
        break;
    }
    if (count != nullptr)
        atomic(*count).fetch_sub(1, std::memory_order_seq_cst);
    return false;
}

// Finishes every entry free that stalled and frees every entry whose owner has exited, then adds 1 to
// readers_epoch if it freed or finished any.
inline void free_dead_entries(stream_header &h, std::span<reader_entry> entries) noexcept {
    bool freed = false;
    for (reader_entry &e : entries) {
        std::uint64_t start = 0;
        std::uint64_t pidns = 0;
        const std::optional<owner_word> w = read_owner(entry_record(e), start, pidns);
        if (!w)
            continue;
        if (w->state() == owner_state::freeing) {
            finish_entry_free(h, e, *w);
            freed = true;
        } else if (owner_dead(*w, start, pidns) && free_entry(h, e, *w)) {
            freed = true;
        }
    }
    if (freed)
        atomic(h.readers_epoch).fetch_add(1, std::memory_order_seq_cst);
}

// Frees the entries and then the waiter slots of processes that have exited.
inline void free_dead_readers(stream_state &s) noexcept {
    free_dead_entries(*s.hdr, {s.readers, s.max_readers});
    free_dead_waiters(s.waiters);
}

inline owned_record sender_record(stream_header &h) noexcept { return {h.sender, h.sender_start, h.sender_pidns}; }

// Whether the stream has ended: the sender's word is ended, which is final.
inline bool sender_ended(stream_header &h, std::memory_order order) noexcept {
    return owner_word::from_bits(atomic(h.sender).load(order)).state() == owner_state::ended;
}

// How long a sender claim may stay without namespace and start before it counts as dead.
inline constexpr std::chrono::milliseconds claim_grace{100};

// Whether the sender recorded as w, an owned or claiming word read with its stamps, has exited.
inline bool sender_dead(stream_header &h, owner_word w, std::uint64_t start, std::uint64_t pidns) noexcept {
    if (owner_dead(w, start, pidns))
        return true;
#ifdef _WIN32
    static_cast<void>(h);
    return false;
#else
    // A claimer stamps its namespace and its start right after its claim. One killed before those stores
    // leaves a claim with neither, which owner_exited cannot judge and so counts as alive for good. A live
    // claimer finishes within microseconds, so a claim still bare after claim_grace belongs to a dead one.
    // Only a process that can stamp its own claim applies this: where it cannot, every claim stays bare.
    // Known limit: a claimer stopped by a debugger or SIGSTOP before those stores is judged dead while alive.
    if (pidns != 0 || start != 0 || current_pidns() == 0 || current_start() == 0)
        return false;
    std::this_thread::sleep_for(claim_grace);
    std::uint64_t later_start = 0;
    std::uint64_t later_pidns = 0;
    const std::optional<owner_word> later = read_owner(sender_record(h), later_start, later_pidns);
    return later && later->bits() == w.bits() && later_start == 0 && later_pidns == 0;
#endif
}

// The slot of position p: a position maps to a slot only modulo the capacity.
inline std::byte *slot_at(const stream_state &s, std::uint64_t p) noexcept {
    return s.slots + p % s.capacity * s.slot_size;
}

// Counts an item the dead sender finished (its seq is even) but did not count: write_pos goes from p to
// p + 1 by compare-and-swap when slot p's seq is 2p + 2, so a second call changes nothing. The item passed
// the gate when it was sent. Wakes waiting readers the way a send does.
inline void complete_last_publish(stream_state &s) noexcept {
    stream_header &h = *s.hdr;
    std::uint64_t p = atomic(h.write_pos).load(std::memory_order_acquire);
    std::byte *slot = slot_at(s, p);
    if (atomic(*reinterpret_cast<std::uint64_t *>(slot)).load(std::memory_order_acquire) != 2 * p + 2)
        return;
    if (!atomic(h.write_pos)
             .compare_exchange_strong(p, p + 1, std::memory_order_acq_rel, std::memory_order_relaxed))
        return;
    std::atomic_thread_fence(std::memory_order_seq_cst);
    notify(s.waiters, h.data_word, h.data_waiting);
}

// Runs the steps of the free of the sender, which is in freeing: step 1 completes the last publish, and the
// word ends in ended. Then wakes every waiting reader.
template <class Hook = no_stop>
void finish_sender_free(stream_state &s, owner_word freeing, Hook hook = {}) noexcept {
    finish_free(
        sender_record(*s.hdr), freeing,
        [&](std::uint32_t) noexcept -> std::uint32_t * {
            complete_last_publish(s);
            return nullptr;
        },
        owner_state::ended, hook);
    notify_all(s.waiters, s.hdr->data_word);
}

// owned or claiming(dead, g) -> claiming(this process, next_gen(g)), then completes the dead sender's last
// publish; the new word, or nullopt if the word changed. start is the dead owner's start, read with w; it
// is cleared first, by compare-and-swap, so that no process judges the new claim by a stamp of the dead.
inline std::optional<owner_word> replace_dead_sender(stream_state &s, owner_word w, std::uint64_t start) noexcept {
    stream_header &h = *s.hdr;
    if (start != 0)
        atomic(h.sender_start)
            .compare_exchange_strong(start, 0, std::memory_order_acq_rel, std::memory_order_relaxed);
    const owner_word claiming = owner_word::pack(current_pid(), next_gen(w.gen()), owner_state::claiming);
    std::uint64_t expected = w.bits();
    if (!atomic(h.sender).compare_exchange_strong(expected, claiming.bits(), std::memory_order_acq_rel,
                                                  std::memory_order_relaxed))
        return std::nullopt;
    // The dead sender may have died between storing the last item's seq and its write_pos; finish that
    // publish so no reader sees the slot rewritten for an item it already took.
    complete_last_publish(s);
    return claiming;
}

// Claims the sender for this process and returns its owned word: status::ended once the stream has ended,
// status::busy while a live process holds the sender. An ending under way is finished first.
inline result<owner_word> claim_sender(stream_state &s) {
    stream_header &h = *s.hdr;
    for (;;) {
        std::uint64_t start = 0;
        std::uint64_t pidns = 0;
        const std::optional<owner_word> w = read_owner(sender_record(h), start, pidns);
        if (!w)
            continue;
        std::optional<owner_word> claiming;
        switch (w->state()) {
        case owner_state::ended:
            return unexpected(status::ended);
        case owner_state::freeing:
            finish_sender_free(s, *w);
            continue;
        case owner_state::free:
            claiming = claim_free(sender_record(h));
            break;
        case owner_state::claiming:
        case owner_state::owned:
            if (!sender_dead(h, *w, start, pidns))
                return unexpected(status::busy);
            claiming = replace_dead_sender(s, *w, start);
            break;
        default:
            return unexpected(status::corrupt);
        }
        // A word that changed is read again, and so is a claim judged dead and freed before its seal.
        if (claiming && seal(sender_record(h), *claiming))
            return owner_word::pack(claiming->pid(), claiming->gen(), owner_state::owned);
    }
}

// Ends the stream when the process holding the sender has exited, or finishes an ending under way, so
// readers drain and then get status::ended.
inline void end_if_sender_died(stream_state &s) noexcept {
    stream_header &h = *s.hdr;
    std::uint64_t start = 0;
    std::uint64_t pidns = 0;
    const std::optional<owner_word> w = read_owner(sender_record(h), start, pidns);
    if (!w)
        return;
    if (w->state() == owner_state::freeing)
        finish_sender_free(s, *w);
    else if ((w->state() == owner_state::owned || w->state() == owner_state::claiming) &&
             sender_dead(h, *w, start, pidns) && begin_free(sender_record(h), *w))
        finish_sender_free(s, owner_word::pack(w->pid(), w->gen(), owner_state::freeing));
}

} // namespace detail

// What a receive returns: the item's position, and how many items this reader skipped since its previous
// receive (always 0 for a lossless reader).
struct received {
    std::uint64_t position;
    std::uint64_t missed;
};

// An open reader, as stream::readers reports it. A position may be one past write_pos until the
// sender, or whoever claims a dead sender, stores write_pos: a reader can take an item before then.
struct reader_info {
    std::uint64_t position;
    read_mode mode;
    std::uint32_t pid;
};

class stream;

// The sender of a stream, in the process that claimed it. Move-only; destroying it closes the stream.
// Calls on one sender must not overlap, except interrupt, which must not overlap close. A reservation
// lasts from begin to publish or abandon; send, send_with and begin give status::busy while one is open,
// and close gives it up.
class stream_sender {
public:
    stream_sender() noexcept = default;
    stream_sender(stream_sender &&other) noexcept
        : s_(std::exchange(other.s_, nullptr)), pid_(other.pid_), gen_(other.gen_), slot_(other.slot_),
          epoch_(other.epoch_), min_(other.min_), reserved_(std::exchange(other.reserved_, nullptr)) {}
    stream_sender &operator=(stream_sender &&other) noexcept {
        if (this != &other) {
            close();
            s_ = std::exchange(other.s_, nullptr);
            pid_ = other.pid_;
            gen_ = other.gen_;
            slot_ = other.slot_;
            epoch_ = other.epoch_;
            min_ = other.min_;
            reserved_ = std::exchange(other.reserved_, nullptr);
        }
        return *this;
    }
    ~stream_sender() { close(); }

    std::uint64_t item_size() const noexcept { return s_ == nullptr ? 0 : s_->item_size; }
    // Copies item, item_size() bytes, into the next slot and publishes it; returns its position. Waits up
    // to timeout while a lossless reader is a full ring behind: status::timeout, at once for 0. Under
    // on_full::release, a timeout instead releases the lossless readers that hold the send back and sends.
    [[nodiscard]] result<std::uint64_t> send(std::span<const std::byte> item, seconds timeout,
                                             on_full policy = on_full::wait);
    // As send, with fill writing the item_size() bytes of the item into the slot. fill must not fail and
    // must not call this sender.
    template <class F>
        requires std::is_nothrow_invocable_v<F &, std::span<std::byte>>
    [[nodiscard]] result<std::uint64_t> send_with(F &&fill, seconds timeout, on_full policy = on_full::wait);
    // Reserves the next slot and returns its item_size() bytes, for the caller to fill and then publish or
    // abandon; the span is the caller's only until publish or abandon. Waits at the gate, and releases
    // readers under policy, as send does; status::busy while this sender holds a reservation. Readers skip
    // the slot until it is published.
    [[nodiscard]] result<std::span<std::byte>> begin(seconds timeout, on_full policy = on_full::wait);
    // Publishes the reserved slot and returns its position; status::range without a reservation.
    [[nodiscard]] result<std::uint64_t> publish() noexcept;
    // Adds doc, one CBOR item of the metadata subset, as the newest version of the stream's metadata, in
    // force from the item the next send publishes, and returns its number. Wakes nobody. status::range for
    // a document the subset refuses or longer than a third of the ring, and for a sender that has closed;
    // status::metadata_full for a stream without a metadata area, and while an item still in the ring or
    // yet to be sent needs the version the add would overwrite: it succeeds after enough sends.
    [[nodiscard]] result<std::uint64_t> add_metadata(std::span<const std::byte> doc);
    // Whether add_metadata(doc) would succeed now: status::metadata_full and status::range as it gives them,
    // and nothing is written. The answer holds until the next send or add on this sender.
    [[nodiscard]] result<void> can_add_metadata(std::span<const std::byte> doc) const;
    // Gives the reservation up. The slot keeps its odd seq, which readers skip, and the next begin reserves
    // the same position.
    void abandon() noexcept;
    // Ends a send waiting in this sender with status::interrupted. Sent while no send waits, it ends the
    // next wait.
    [[nodiscard]] result<void> interrupt();
    // Ends the stream: readers receive what is buffered, then status::ended.
    void close() noexcept;

private:
    friend class stream;
    result<void> gate(std::uint64_t p, seconds timeout, on_full policy);
    std::uint64_t lossless_min(std::uint64_t p, std::uint64_t floor) const noexcept;
    result<std::uint64_t> add_or_check(std::span<const std::byte> doc, bool check_only) const;

    detail::stream_state *s_ = nullptr;
    std::uint32_t pid_ = 0;
    // The generation of this sender's claim of the sender's word.
    std::uint32_t gen_ = 0;
    std::uint16_t slot_ = 0;
    std::uint32_t epoch_ = 0;
    std::uint64_t min_ = 0;
    std::byte *reserved_ = nullptr;
};

// A reader of a stream, in the process that opened it. Move-only; destroying it closes it. Calls on one
// reader must not overlap, except interrupt and metadata_version_at, which must not overlap close.
class stream_reader {
public:
    stream_reader() noexcept = default;
    stream_reader(stream_reader &&other) noexcept
        : s_(std::exchange(other.s_, nullptr)), pid_(other.pid_), gen_(other.gen_), entry_(other.entry_),
          slot_(other.slot_), mode_(other.mode_), r_(other.r_), missed_(other.missed_), started_(other.started_) {}
    stream_reader &operator=(stream_reader &&other) noexcept {
        if (this != &other) {
            close();
            s_ = std::exchange(other.s_, nullptr);
            pid_ = other.pid_;
            gen_ = other.gen_;
            entry_ = other.entry_;
            slot_ = other.slot_;
            mode_ = other.mode_;
            r_ = other.r_;
            missed_ = other.missed_;
            started_ = other.started_;
        }
        return *this;
    }
    ~stream_reader() { close(); }

    read_mode mode() const noexcept { return mode_; }
    // The position the next receive starts from.
    std::uint64_t position() const noexcept { return r_; }
    // Items skipped since the reader opened; for a lossless reader, the items it lost to releases.
    std::uint64_t missed() const noexcept { return missed_; }
    std::uint64_t item_size() const noexcept { return s_ == nullptr ? 0 : s_->item_size; }
    // Copies the next item into out, at least item_size() bytes. Waits up to timeout for one:
    // status::timeout, at once for 0; status::ended once the sender has closed or died and every item it
    // published was received; status::interrupted after interrupt(). A lossless reader the sender released
    // gets status::released, with missed() raised by the items it lost and the reader moved to the newest
    // item, so the next receive goes on from there.
    [[nodiscard]] result<received> receive(std::span<std::byte> out, seconds timeout);
    // As receive, with copy given the item's bytes in the slot. The sender may change them during the
    // copy, so copy must only copy; the call returns once it has checked that they did not change, and
    // otherwise moves on as the mode says.
    template <class F>
        requires std::is_nothrow_invocable_v<F &, std::span<const std::byte>>
    [[nodiscard]] result<received> receive_with(F &&copy, seconds timeout);
    // Copies the item at position into out, at least item_size() bytes, waiting up to timeout until the
    // sender has sent it, as receive waits: status::timeout, status::ended once the sender has closed or died
    // without sending it, status::interrupted after interrupt(). status::not_found once the ring no longer
    // holds the item, before the call or during the copy, with error().found the oldest position the ring
    // held; status::range for a position above (UINT64_MAX - 2) / 2. Changes neither position() nor missed(),
    // and never reports a release, which the next receive does.
    [[nodiscard]] result<received> fetch(std::uint64_t position, std::span<std::byte> out, seconds timeout);
    // As fetch, with copy given the item's bytes in the slot, under the same rule as receive_with's copy.
    template <class F>
        requires std::is_nothrow_invocable_v<F &, std::span<const std::byte>>
    [[nodiscard]] result<received> fetch_with(std::uint64_t position, F &&copy, seconds timeout);
    // Ends a receive waiting in this reader with status::interrupted. Sent while no receive waits, it ends
    // the next wait.
    [[nodiscard]] result<void> interrupt();
    // The metadata version in force at an item's position, such as one receive returned: the newest
    // version added at or before it. status::not_found when that version has been overwritten or the stream
    // has no metadata.
    [[nodiscard]] result<std::uint64_t> metadata_version_at(std::uint64_t position) const;
    void close() noexcept;

private:
    friend class stream;
    result<void> wait_for_data(std::uint64_t position, detail::clock::time_point deadline);
    template <class F> bool take(std::uint64_t position, F &copy) noexcept;
    void advance() noexcept;
    void wake_sender() noexcept;

    detail::stream_state *s_ = nullptr;
    std::uint32_t pid_ = 0;
    // The generation of this reader's claim of its entry.
    std::uint32_t gen_ = 0;
    std::uint32_t entry_ = 0;
    std::uint16_t slot_ = 0;
    read_mode mode_ = read_mode::lossless;
    std::uint64_t r_ = 0;
    std::uint64_t missed_ = 0;
    bool started_ = false;
};

// A stream segment, mapped into this process. Move-only; the destructor releases it. Senders and
// readers made from it must not outlive it.
class stream {
public:
    stream() noexcept = default;
    stream(stream &&other) noexcept : s_(std::exchange(other.s_, nullptr)) {}
    stream &operator=(stream &&other) noexcept {
        stream(std::move(other)).swap(*this);
        return *this;
    }
    ~stream() { delete s_; }

    // Creates a stream of capacity slots whose item is described by item, an entry at offset 0 whose span
    // create sets, and types; status::range for a shape it cannot lay out. metadata asks for a metadata
    // area, placed after the description table, whose version 1 is metadata.initial when that is not
    // empty, in force from position 0.
    [[nodiscard]] static result<stream> create(std::string_view name, std::span<const std::byte> types,
                                               const stored_field &item, std::uint64_t capacity,
                                               std::uint32_t max_readers, std::uint64_t schema_hash,
                                               const metadata_spec &metadata = {});
    // Opens the stream called name, waiting up to timeout for a creator that has not finished. The caller
    // compares schema_hash() with its own.
    [[nodiscard]] static result<stream> open(std::string_view name, seconds timeout);
    // Takes over a handle made by another build, such as the one in a "sharedbox_stream" capsule: checks
    // the segment at capsule->base as open does and, on success, clears capsule->release; destroying the
    // stream then calls the release it had. status::kind_mismatch for a box's handle.
    [[nodiscard]] static result<stream> from_capsule(sbx_handle *capsule);
    // A stream with its own mapping of the same segment, which claims no sender and opens no reader.
    // status::range for a stream made by from_capsule.
    [[nodiscard]] result<stream> duplicate() const;
    // A heap sbx_handle that owns this stream; its release destroys the stream, and the caller deletes the
    // struct. nullptr when allocation fails, leaving the stream as it was.
    [[nodiscard]] sbx_handle *to_capsule() &&;

    std::string_view name() const noexcept { return s_->name; }
    std::uint64_t schema_hash() const noexcept { return s_->schema_hash; }
    std::uint64_t create_id() const noexcept { return s_->create_id; }
    std::uint64_t capacity() const noexcept { return s_->capacity; }
    std::uint32_t max_readers() const noexcept { return s_->max_readers; }
    // The segment's major version, which is 2: open refuses any other.
    std::uint16_t major_version() const noexcept { return s_->layout_major; }
    // The segment's minor version, or this header's if that is lower.
    std::uint16_t minor_version() const noexcept { return s_->layout_minor; }
    // Bytes of one item, a length prefix included.
    std::uint64_t item_size() const noexcept { return s_->item_size; }
    // Valid while this stream lives.
    type_view item_type() const noexcept { return {&s_->types, s_->types.field(0)}; }
    std::span<const std::byte> types_table() const noexcept { return s_->types.bytes(); }
    void *base() const noexcept { return s_->hdr; }
    std::uint64_t size() const noexcept { return s_->size; }
    // Claims the sender for this process: status::busy while another sender is held, status::ended once a
    // sender has closed the stream or a reader ended it, status::no_slot when no waiter slot is free,
    // status::range for an item that is, or holds, a kind this header does not know, status::corrupt for a
    // sender's word in no known state.
    [[nodiscard]] result<stream_sender> sender();
    // Opens a reader starting at the newest item or the oldest the ring still holds: status::no_slot when
    // max_readers are open.
    [[nodiscard]] result<stream_reader> reader(read_mode mode, start_at start);
    // The position the next send publishes, which is the number of items sent.
    std::uint64_t write_position() const noexcept {
        return detail::atomic(s_->hdr->write_pos).load(std::memory_order_acquire);
    }
    bool ended() const noexcept { return detail::sender_ended(*s_->hdr, std::memory_order_acquire); }
    // The pid holding the sender, 0 when none does.
    std::uint32_t sender_pid() const noexcept {
        return detail::owner_word::from_bits(detail::atomic(s_->hdr->sender).load(std::memory_order_acquire))
            .pid();
    }
    // The newest version of the metadata with acquire; 0 when there is none or the stream has no metadata
    // area.
    std::uint64_t metadata_head() const noexcept;
    // The length in bytes of version's document: status::not_found when the stream does not hold it.
    [[nodiscard]] result<std::uint32_t> metadata_length(std::uint64_t version) const;
    // Copies version's document into out and returns its length; status::range for an out shorter than the
    // document, and otherwise as metadata_length.
    [[nodiscard]] result<std::uint32_t> read_metadata(std::uint64_t version, std::span<std::byte> out) const;
    // Fills out with the open readers, as many as fit, and returns how many are open.
    std::size_t readers(std::span<reader_info> out) const noexcept;

private:
    explicit stream(detail::stream_state *s) noexcept : s_(s) {}
    void swap(stream &other) noexcept { std::swap(s_, other.s_); }

    detail::stream_state *s_ = nullptr;
};

inline result<stream> stream::create(std::string_view name, std::span<const std::byte> types,
                                     const stored_field &item, std::uint64_t capacity, std::uint32_t max_readers,
                                     std::uint64_t schema_hash, const metadata_spec &metadata) {
    if (!detail::name_ok(name) || capacity < min_stream_capacity || max_readers == 0 ||
        max_readers > max_stream_readers || types.size() > max_types_size || types.size() % 8 != 0 ||
        item.offset != 0)
        return unexpected(status::range);
    detail::type_table parsed;
    stored_field entry = item;
    // A table the caller built wrong is its mistake, status::range; running out of memory is not.
    if (const status rc = parsed.parse_filling(types, {&entry, 1}); rc != status::ok)
        return unexpected(rc == status::os ? status::os : status::range);
    const detail::type_ref &type = parsed.field(0);
    if (!detail::kind_known(type.kind) || type.kind == kind_attr ||
        (type.node != detail::no_node && parsed.node(type.node).holds_unknown))
        return unexpected(status::range);
    const std::uint64_t slot_size = detail::round_up(detail::item_start(type.alignment) + type.size, 64);
    const auto types_size = static_cast<std::uint32_t>(types.size());
    detail::stream_shape shape;
    if (!detail::stream_shape_of(capacity, slot_size, max_readers, types_size, shape))
        return unexpected(status::range);
    const result<detail::metadata_plan> plan = detail::plan_metadata(metadata);
    if (!plan)
        return unexpected(plan.error());
    std::uint64_t area_at = 0, size = shape.size;
    if (plan->area_size != 0) {
        area_at = detail::round_up(shape.types + types_size, detail::align64);
        if (plan->area_size > max_stream_size - area_at)
            return unexpected(status::range);
        size = detail::round_up(area_at + plan->area_size, page_size);
    }
    const auto waiter_slots = static_cast<std::uint16_t>(max_readers + 1);
    std::unique_ptr<detail::stream_state> s = detail::make_stream_state(name, waiter_slots);
    if (s == nullptr)
        return unexpected(status::os);
    const result<std::uint64_t> id = detail::random_id();
    if (!id)
        return unexpected(id.error());
    result<detail::os_mapping> map = detail::map_create(name, size);
    if (!map)
        return unexpected(map.error());
    auto *base = static_cast<std::byte *>(map->base());
    stream_header &h = *reinterpret_cast<stream_header *>(base);
    h.common.layout_major = layout_major;
    h.common.layout_minor = layout_minor;
    h.common.schema_hash = schema_hash;
    h.common.create_id = *id;
    h.common.creator_start = detail::current_start();
    h.common.creator_pidns = detail::current_pidns();
    h.common.creator_pid = detail::current_pid();
    h.common.waiter_slots = waiter_slots;
    h.common.size = size;
    h.capacity = capacity;
    h.slot_size = slot_size;
    h.types_size = types_size;
    h.item = entry;
    h.max_readers = max_readers;
    h.metadata_size = static_cast<std::uint32_t>(plan->area_size);
    h.metadata = area_at;
    if (!types.empty())
        std::memcpy(base + shape.types, types.data(), types.size());
    if (plan->area_size != 0) {
        if (const status rc = detail::init_metadata(base + area_at, metadata.versions, plan->ring_size);
            rc != status::ok) {
            static_cast<void>(unlink(name));
            return unexpected(rc);
        }
        if (!metadata.initial.empty()) {
            const result<std::uint64_t> added = detail::add_metadata(
                base + area_at, detail::copy_metadata_line(base + area_at), detail::atomic(h.metadata_head),
                metadata.initial, 0, [](std::uint64_t) { return true; });
            if (!added) {
                static_cast<void>(unlink(name));
                return unexpected(added.error());
            }
        }
    }
    s->map = std::move(*map);
    if (const status rc = detail::bind_stream(*s, base, detail::stream_layout::copy_header(base));
        rc != status::ok) {
        static_cast<void>(unlink(name));
        return unexpected(rc);
    }
    // Stored last, so a process that sees the magic sees everything above.
    detail::atomic(h.common.magic).store(stream_magic, std::memory_order_release);
    return stream(s.release());
}

inline result<stream> stream::open(std::string_view name, seconds timeout) {
    if (!detail::name_ok(name) || !detail::timeout_ok(timeout, false))
        return unexpected(status::range);
    detail::backoff wait(timeout.count());
    result<detail::os_mapping> map = detail::map_open(name, wait);
    if (!map)
        return unexpected(map.error());
    if (!detail::wait_published(map->base(), wait))
        return unexpected(status::not_found);
    const result<stream_header> opened = detail::open_header<detail::stream_layout>(map->base(), map->size());
    if (!opened)
        return unexpected(opened.error());
    std::unique_ptr<detail::stream_state> s = detail::make_stream_state(name, opened->common.waiter_slots);
    if (s == nullptr)
        return unexpected(status::os);
    s->map = std::move(*map);
    if (const status rc = detail::bind_stream(*s, s->map.base(), *opened); rc != status::ok)
        return unexpected(detail::types_error(rc, s->types));
    detail::free_dead_waiters(s->waiters);
    return stream(s.release());
}

inline result<stream> stream::from_capsule(sbx_handle *capsule) {
    if (capsule == nullptr || capsule->release == nullptr || capsule->base == nullptr ||
        capsule->handle_version < 1 || capsule->name == nullptr)
        return unexpected(status::range);
    std::size_t length = 0;
    while (length <= name_max && capsule->name[length] != '\0')
        ++length;
    const std::string_view name(capsule->name, length);
    if (!detail::name_ok(name))
        return unexpected(status::range);
    if (capsule->size < page_size ||
        detail::atomic(static_cast<common_header *>(capsule->base)->magic).load(std::memory_order_acquire) == 0)
        return unexpected(status::corrupt);
    const result<stream_header> opened = detail::open_header<detail::stream_layout>(capsule->base, capsule->size);
    if (!opened)
        return unexpected(opened.error());
    std::unique_ptr<detail::stream_state> s = detail::make_stream_state(name, opened->common.waiter_slots);
    if (s == nullptr)
        return unexpected(status::os);
    if (const status rc = detail::bind_stream(*s, capsule->base, *opened); rc != status::ok)
        return unexpected(detail::types_error(rc, s->types));
    s->foreign = *capsule;
    capsule->release = nullptr;
    detail::free_dead_waiters(s->waiters);
    return stream(s.release());
}

inline result<stream> stream::duplicate() const {
    const detail::stream_state &src = *s_;
    if (src.foreign.release != nullptr)
        return unexpected(status::range);
    result<detail::os_mapping> map = detail::duplicate_mapping(src.map);
    if (!map)
        return unexpected(map.error());
    // Checked again as open checks it: another process may have written the header since this stream opened.
    const result<stream_header> opened = detail::open_header<detail::stream_layout>(map->base(), map->size());
    if (!opened)
        return unexpected(opened.error());
    std::unique_ptr<detail::stream_state> s = detail::make_stream_state(src.name, opened->common.waiter_slots);
    if (s == nullptr)
        return unexpected(status::os);
    s->map = std::move(*map);
    if (const status rc = detail::bind_stream(*s, s->map.base(), *opened); rc != status::ok)
        return unexpected(detail::types_error(rc, s->types));
    return stream(s.release());
}

namespace detail {

inline void release_owned_stream(sbx_handle *h) noexcept {
    delete static_cast<stream *>(h->private_data);
    h->release = nullptr;
    h->private_data = nullptr;
    h->base = nullptr;
}

} // namespace detail

inline sbx_handle *stream::to_capsule() && {
    std::unique_ptr<sbx_handle> out(new (std::nothrow) sbx_handle{});
    if (out == nullptr)
        return nullptr;
    auto *owner = new (std::nothrow) stream(std::move(*this));
    if (owner == nullptr)
        return nullptr;
    out->layout_major = owner->major_version();
    out->layout_minor = owner->minor_version();
    out->handle_version = handle_version;
    out->base = owner->base();
    out->size = owner->size();
    out->name = owner->s_->name;
    out->release = detail::release_owned_stream;
    out->private_data = owner;
    return out.release();
}

inline result<stream_sender> stream::sender() {
    detail::stream_state &s = *s_;
    if (s.opaque)
        return unexpected(status::range);
    if (ended())
        return unexpected(status::ended);
    const result<std::uint16_t> slot = detail::claim_slot(s.waiters);
    if (!slot)
        return unexpected(slot.error());
    const result<detail::owner_word> owned = detail::claim_sender(s);
    if (!owned) {
        detail::release_slot(s.waiters, *slot);
        return unexpected(owned.error());
    }
    stream_sender out;
    out.s_ = s_;
    out.pid_ = owned->pid();
    out.gen_ = owned->gen();
    out.slot_ = *slot;
    return out;
}

inline result<stream_reader> stream::reader(read_mode mode, start_at start) {
    if (mode != read_mode::lossless && mode != read_mode::lossy && mode != read_mode::latest)
        return unexpected(status::range);
    detail::stream_state &s = *s_;
    stream_header &h = *s.hdr;
    detail::free_dead_readers(s);
    const result<std::uint16_t> slot = detail::claim_slot(s.waiters);
    if (!slot)
        return unexpected(slot.error());
    for (std::uint32_t i = 0; i < s.max_readers; ++i) {
        reader_entry &e = s.readers[i];
        std::optional<detail::owner_word> claiming;
        std::uint64_t r = 0;
        // A claimer judged dead and freed before its mode is stored claims again.
        for (;;) {
            claiming = detail::claim_free(detail::entry_record(e));
            if (!claiming)
                break;
            if (!detail::seal(detail::entry_record(e), *claiming))
                continue;
            const std::uint64_t w = detail::atomic(h.write_pos).load(std::memory_order_acquire);
            r = start == start_at::newest ? (w == 0 ? 0 : w - 1) : (w > s.capacity ? w - s.capacity : 0);
            // A reader below the floor would be released at its first receive.
            if (mode == read_mode::lossless)
                r = (std::max)(r, detail::atomic(h.release_floor).load(std::memory_order_acquire));
            // The position before the mode: the sender counts an entry once its mode says lossless.
            detail::atomic(e.position).store(r, std::memory_order_release);
            if (detail::store_mode(h, e, *claiming, mode))
                break;
        }
        if (!claiming)
            continue;
        detail::atomic(h.readers_epoch).fetch_add(1, std::memory_order_seq_cst);
        // With the fence the sender issues after each send, the sender's next gate sees this reader
        // before it can overwrite a slot this reader has read; see send_with.
        std::atomic_thread_fence(std::memory_order_seq_cst);
        stream_reader out;
        out.s_ = s_;
        out.pid_ = claiming->pid();
        out.gen_ = claiming->gen();
        out.entry_ = i;
        out.slot_ = *slot;
        out.mode_ = mode;
        out.r_ = r;
        return out;
    }
    detail::release_slot(s.waiters, *slot);
    return unexpected(status::no_slot);
}

inline std::size_t stream::readers(std::span<reader_info> out) const noexcept {
    std::size_t open = 0;
    for (std::uint32_t i = 0; i < s_->max_readers; ++i) {
        reader_entry &e = s_->readers[i];
        const detail::guard_word mode =
            detail::guard_word::from_bits(detail::atomic(e.mode).load(std::memory_order_acquire));
        if (mode.bits() == 0)
            continue;
        if (open < out.size())
            out[open] = {
                detail::atomic(e.position).load(std::memory_order_acquire), static_cast<read_mode>(mode.value()),
                detail::owner_word::from_bits(detail::atomic(e.owner).load(std::memory_order_acquire)).pid()};
        ++open;
    }
    return open;
}

inline std::uint64_t stream::metadata_head() const noexcept {
    return s_->metadata == nullptr ? 0 : detail::atomic(s_->hdr->metadata_head).load(std::memory_order_acquire);
}

inline result<std::uint32_t> stream::metadata_length(std::uint64_t version) const {
    if (s_->metadata == nullptr)
        return unexpected(status::not_found);
    return detail::metadata_length(s_->metadata, s_->metadata_first, version);
}

inline result<std::uint32_t> stream::read_metadata(std::uint64_t version, std::span<std::byte> out) const {
    if (s_->metadata == nullptr)
        return unexpected(status::not_found);
    return detail::read_metadata(s_->metadata, s_->metadata_first, version, out);
}

inline result<std::uint64_t> stream_sender::add_metadata(std::span<const std::byte> doc) {
    return add_or_check(doc, false);
}

inline result<void> stream_sender::can_add_metadata(std::span<const std::byte> doc) const {
    const result<std::uint64_t> checked = add_or_check(doc, true);
    if (!checked)
        return unexpected(checked.error());
    return {};
}

inline result<std::uint64_t> stream_sender::add_or_check(std::span<const std::byte> doc, bool check_only) const {
    if (s_ == nullptr || detail::current_pid() != pid_)
        return unexpected(status::range);
    detail::stream_state &s = *s_;
    if (s.metadata == nullptr)
        return unexpected(status::metadata_full);
    // Only this sender stores write_pos, so this must not run at the same time as send or begin on the
    // same sender. Version u may go once every item under it has left the ring, that is
    // once the position of version u + 1 is at most write_pos - capacity.
    const std::uint64_t p = detail::atomic(s.hdr->write_pos).load(std::memory_order_relaxed);
    return detail::add_metadata(
        s.metadata, s.metadata_first, detail::atomic(s.hdr->metadata_head), doc, p,
        [&](std::uint64_t next) noexcept { return p >= s.capacity && next <= p - s.capacity; }, false, check_only);
}

inline result<std::uint64_t> stream_reader::metadata_version_at(std::uint64_t position) const {
    if (s_ == nullptr)
        return unexpected(status::range);
    const detail::stream_state &s = *s_;
    if (s.metadata == nullptr)
        return unexpected(status::not_found);
    return detail::metadata_version_at(s.metadata, s.metadata_first,
                                       detail::atomic(s.hdr->metadata_head).load(std::memory_order_acquire),
                                       position);
}

// The smallest position a lossless reader still has to read, leaving out readers below floor; p when
// there is none.
inline std::uint64_t stream_sender::lossless_min(std::uint64_t p, std::uint64_t floor) const noexcept {
    std::uint64_t least = p;
    for (std::uint32_t i = 0; i < s_->max_readers; ++i) {
        reader_entry &e = s_->readers[i];
        if (detail::guard_word::from_bits(detail::atomic(e.mode).load(std::memory_order_seq_cst)).value() !=
            static_cast<std::uint8_t>(read_mode::lossless))
            continue;
        const std::uint64_t position = detail::atomic(e.position).load(std::memory_order_seq_cst);
        if (position < floor)
            continue;
        least = (std::min)(least, position);
    }
    return least;
}

// Returns once the slot of position p holds nothing a lossless reader still needs. The table is read
// only when a lossless reader is open, and rescanned only when the cached minimum would stop p or a
// reader joined or left. Under on_full::release a wait that times out raises the floor to release the
// readers a full ring behind p.
inline result<void> stream_sender::gate(std::uint64_t p, seconds timeout, on_full policy) {
    detail::stream_state &s = *s_;
    stream_header &h = *s.hdr;
    if (detail::atomic(h.lossless_readers).load(std::memory_order_seq_cst) == 0)
        return {};
    // Only this sender stores the floor.
    const std::uint64_t floor = detail::atomic(h.release_floor).load(std::memory_order_relaxed);
    auto timed_out = [&]() noexcept -> result<void> {
        if (policy != on_full::release)
            return unexpected(status::timeout);
        // Exactly the readers with position + capacity <= p hold p back.
        const std::uint64_t raised = p - s.capacity + 1;
        epoch_ = detail::atomic(h.readers_epoch).load(std::memory_order_seq_cst);
        const std::uint64_t m = lossless_min(p, raised);
        // A floor left above raised stays, so the floor only grows.
        detail::atomic(h.release_floor).store((std::max)(raised, floor), std::memory_order_relaxed);
        // Orders the floor before the odd seq begin stores next, so a reader whose copy fails on that seq
        // sees the floor.
        std::atomic_thread_fence(std::memory_order_release);
        min_ = m;
        return {};
    };
    const std::uint32_t epoch = detail::atomic(h.readers_epoch).load(std::memory_order_seq_cst);
    if (epoch != epoch_ || p >= min_ + s.capacity) {
        epoch_ = epoch;
        min_ = lossless_min(p, floor);
    }
    if (p < min_ + s.capacity)
        return {};
    if (timeout == seconds(0))
        return timed_out();
    const detail::clock::time_point deadline =
        detail::clock::now() + std::chrono::duration_cast<detail::clock::duration>(timeout);
    if (deadline > detail::clock::now()) {
        for (unsigned i = 0; i < spin_before_sleep; ++i) {
            epoch_ = detail::atomic(h.readers_epoch).load(std::memory_order_seq_cst);
            min_ = lossless_min(p, floor);
            if (p < min_ + s.capacity)
                return {};
            detail::cpu_relax();
        }
    }
    for (;;) {
        const auto left =
            (std::max)(std::chrono::duration_cast<seconds>(deadline - detail::clock::now()), seconds(0));
        const result<wake> woken = detail::wait_on(
            s.waiters, slot_, h.space_word,
            [&]() noexcept {
                epoch_ = detail::atomic(h.readers_epoch).load(std::memory_order_seq_cst);
                min_ = lossless_min(p, floor);
                return p < min_ + s.capacity;
            },
            (std::min)(left, seconds(liveness_delay)), h.space_waiting);
        if (woken)
            return *woken == wake::interrupted ? result<void>(unexpected(status::interrupted)) : result<void>();
        if (woken.error().code != status::timeout)
            return unexpected(woken.error());
        if (detail::clock::now() >= deadline)
            return timed_out();
        detail::free_dead_readers(s);
    }
}

inline result<std::span<std::byte>> stream_sender::begin(seconds timeout, on_full policy) {
    if (s_ == nullptr || detail::current_pid() != pid_ || !detail::timeout_ok(timeout, true))
        return unexpected(status::range);
    if (reserved_ != nullptr)
        return unexpected(status::busy);
    detail::stream_state &s = *s_;
    stream_header &h = *s.hdr;
    // Only this sender stores write_pos.
    const std::uint64_t p = detail::atomic(h.write_pos).load(std::memory_order_relaxed);
    if (const result<void> open = gate(p, timeout, policy); !open)
        return unexpected(open.error());
    std::byte *slot = detail::slot_at(s, p);
    detail::atomic(*reinterpret_cast<std::uint64_t *>(slot)).store(2 * p + 1, std::memory_order_relaxed);
    // Keeps the item stores that follow from moving before the odd seq, as a box write's lock does.
    std::atomic_thread_fence(std::memory_order_release);
    reserved_ = slot;
    return std::span<std::byte>(slot + s.item_offset, s.item_size);
}

inline result<std::uint64_t> stream_sender::publish() noexcept {
    if (s_ == nullptr || reserved_ == nullptr || detail::current_pid() != pid_)
        return unexpected(status::range);
    detail::stream_state &s = *s_;
    stream_header &h = *s.hdr;
    const std::uint64_t p = detail::atomic(h.write_pos).load(std::memory_order_relaxed);
    if (s.stamps) [[unlikely]] {
        std::int64_t now = 0;
        detail::stamp(s.types, s.types.field(0), reserved_ + s.item_offset, now);
    }
    detail::atomic(*reinterpret_cast<std::uint64_t *>(std::exchange(reserved_, nullptr)))
        .store(2 * p + 2, std::memory_order_release);
    detail::atomic(h.write_pos).store(p + 1, std::memory_order_release);
    // A waiting reader counts itself in data_waiting before it reads write_pos, so either it sees p + 1
    // or this load sees its count. The same fence orders this send's slot stores before the next gate's
    // load of lossless_readers, which a joining reader's fence pairs with.
    std::atomic_thread_fence(std::memory_order_seq_cst);
    detail::notify(s.waiters, h.data_word, h.data_waiting);
    return p;
}

inline void stream_sender::abandon() noexcept { reserved_ = nullptr; }

template <class F>
    requires std::is_nothrow_invocable_v<F &, std::span<std::byte>>
result<std::uint64_t> stream_sender::send_with(F &&fill, seconds timeout, on_full policy) {
    const result<std::span<std::byte>> slot = begin(timeout, policy);
    if (!slot)
        return unexpected(slot.error());
    fill(*slot);
    return publish();
}

inline result<std::uint64_t> stream_sender::send(std::span<const std::byte> item, seconds timeout,
                                                 on_full policy) {
    if (s_ == nullptr || item.size() != s_->item_size)
        return unexpected(status::range);
    return send_with(
        [&](std::span<std::byte> slot) noexcept { std::memcpy(slot.data(), item.data(), item.size()); }, timeout,
        policy);
}

inline result<void> stream_sender::interrupt() {
    if (s_ == nullptr)
        return unexpected(status::range);
    return detail::interrupt_slot(s_->waiters, slot_, s_->hdr->space_word);
}

inline void stream_sender::close() noexcept {
    if (s_ == nullptr)
        return;
    detail::stream_state &s = *s_;
    // A child of fork leaves its parent's sender alone.
    if (detail::current_pid() == pid_) {
        // A sender judged dead and ended by another process leaves the stream as it is.
        if (detail::begin_free(detail::sender_record(*s.hdr),
                               detail::owner_word::pack(pid_, gen_, detail::owner_state::owned)))
            detail::finish_sender_free(s, detail::owner_word::pack(pid_, gen_, detail::owner_state::freeing));
        detail::release_slot(s.waiters, slot_);
    }
    reserved_ = nullptr;
    s_ = nullptr;
}

inline result<void> stream_reader::wait_for_data(std::uint64_t position, detail::clock::time_point deadline) {
    stream_header &h = *s_->hdr;
    if (detail::sender_ended(h, std::memory_order_acquire) &&
        detail::atomic(h.write_pos).load(std::memory_order_acquire) <= position)
        return unexpected(status::ended);
    if (deadline > detail::clock::now()) {
        for (unsigned i = 0; i < spin_before_sleep; ++i) {
            if (detail::atomic(h.write_pos).load(std::memory_order_seq_cst) > position)
                return {};
            detail::cpu_relax();
        }
    }
    for (;;) {
        // write_pos is read after the sender's word, which ends after the last write_pos.
        if (detail::sender_ended(h, std::memory_order_acquire) &&
            detail::atomic(h.write_pos).load(std::memory_order_acquire) <= position)
            return unexpected(status::ended);
        const detail::clock::duration left = deadline - detail::clock::now();
        if (left <= detail::clock::duration::zero())
            return unexpected(status::timeout);
        const result<wake> woken = detail::wait_on(
            s_->waiters, slot_, h.data_word,
            [&]() noexcept {
                return detail::atomic(h.write_pos).load(std::memory_order_seq_cst) > position ||
                       detail::sender_ended(h, std::memory_order_seq_cst);
            },
            (std::min)(std::chrono::duration_cast<seconds>(left), seconds(liveness_delay)), h.data_waiting);
        if (woken)
            return *woken == wake::interrupted ? result<void>(unexpected(status::interrupted)) : result<void>();
        if (woken.error().code != status::timeout)
            return unexpected(woken.error());
        detail::end_if_sender_died(*s_);
    }
}

// Publishes this reader's position and, for a lossless reader, wakes a sender waiting for space.
inline void stream_reader::advance() noexcept {
    detail::atomic(s_->readers[entry_].position).store(r_, std::memory_order_release);
    if (mode_ != read_mode::lossless)
        return;
    // The sender counts itself in space_waiting before it rescans the positions, so either it sees this
    // position or wake_sender's load sees its count.
    std::atomic_thread_fence(std::memory_order_seq_cst);
    wake_sender();
}

// Wakes a sender waiting for space. The caller stores its position and issues a seq_cst fence first.
inline void stream_reader::wake_sender() noexcept {
    detail::stream_state &s = *s_;
    stream_header &h = *s.hdr;
    detail::notify(s.waiters, h.space_word, h.space_waiting);
}

// Copies the item at position when its slot still holds it whole: its seq reads 2 * position + 2 before and
// after the copy.
template <class F> bool stream_reader::take(std::uint64_t position, F &copy) noexcept {
    const detail::stream_state &s = *s_;
    std::byte *slot = detail::slot_at(s, position);
    auto seq = detail::atomic(*reinterpret_cast<std::uint64_t *>(slot));
    const std::uint64_t expected = 2 * position + 2;
    if (seq.load(std::memory_order_acquire) != expected)
        return false;
    copy(std::span<const std::byte>(slot + s.item_offset, s.item_size));
    std::atomic_thread_fence(std::memory_order_acquire);
    return seq.load(std::memory_order_relaxed) == expected;
}

template <class F>
    requires std::is_nothrow_invocable_v<F &, std::span<const std::byte>>
result<received> stream_reader::receive_with(F &&copy, seconds timeout) {
    if (s_ == nullptr || detail::current_pid() != pid_ || !detail::timeout_ok(timeout, true))
        return unexpected(status::range);
    detail::stream_state &s = *s_;
    stream_header &h = *s.hdr;
    const detail::clock::time_point deadline =
        detail::clock::now() + std::chrono::duration_cast<detail::clock::duration>(timeout);
    const std::uint64_t missed_before = missed_;
    for (;;) {
        // A slot whose seq is 2 * r_ + 2 holds item r_ whole, so write_pos need not be read: it is only
        // needed to decide whether to wait, where a lap was lost, and to find the newest item. A later
        // lap shows a larger seq and fails this check. A reader may take an item a moment before the
        // sender stores write_pos for it, so r_ may be write_pos + 1 and "nothing to read" is write_pos <= r_.
        if (mode_ != read_mode::latest && take(r_, copy)) {
            const received out{r_, missed_ - missed_before};
            ++r_;
            started_ = true;
            advance();
            return out;
        }
        const std::uint64_t w = detail::atomic(h.write_pos).load(std::memory_order_acquire);
        if (w <= r_) {
            if (const result<void> waited = wait_for_data(r_, deadline); !waited)
                return unexpected(waited.error());
            continue;
        }
        if (mode_ == read_mode::lossy && w - r_ > s.capacity) {
            // A lapped reader is slower than the sender. It restarts at the middle of the ring and gives up
            // the older half: the oldest item is in the slot the sender writes next, so a restart there
            // leaves one sender period for each copy, and the reader is lapped again at once.
            const std::uint64_t kept = s.capacity - s.capacity / 2;
            missed_ += w - kept - r_;
            r_ = w - kept;
        } else if (mode_ == read_mode::latest && w - r_ > 1) {
            missed_ += w - 1 - r_;
            r_ = w - 1;
        }
        const bool kept = take(r_, copy);
        if (!kept) {
            if (mode_ == read_mode::lossless) {
                // Whichever of take's seq loads failed read a seq stored after the sender's release fence, so
                // this acquire fence synchronizes with that fence and the floor is seen. A reader without an
                // item yet is checked too, or it would skip ahead untold.
                std::atomic_thread_fence(std::memory_order_acquire);
                const std::uint64_t floor = detail::atomic(h.release_floor).load(std::memory_order_acquire);
                if (r_ < floor) {
                    const std::uint64_t next = (std::max)(w - 1, floor);
                    missed_ += next - r_;
                    r_ = next;
                    started_ = false;
                    detail::atomic(s.readers[entry_].position).store(r_, std::memory_order_release);
                    detail::atomic(h.readers_epoch).fetch_add(1, std::memory_order_seq_cst);
                    // As at open: the sender's next gate sees the new position before it overwrites it.
                    std::atomic_thread_fence(std::memory_order_seq_cst);
                    // A sender that ignores the floor still waits on this position; without the wake it
                    // would sleep until its liveness delay.
                    wake_sender();
                    return unexpected(status::released);
                }
            }
            // The sender wrote a later position over this slot. A lossless reader's first positions may be
            // overwritten before the sender sees it joined, which is not a miss; after its first item the
            // gate keeps the sender off its slots.
            if (mode_ == read_mode::lossless && started_)
                return unexpected(status::corrupt);
            if (mode_ != read_mode::lossless)
                ++missed_;
            ++r_;
            // A sender that overwrites each item during its copy keeps this loop from reaching wait_for_data,
            // the only other place that looks at the deadline.
            if (mode_ != read_mode::lossless && detail::clock::now() >= deadline)
                return unexpected(status::timeout);
            continue;
        }
        const received out{r_, missed_ - missed_before};
        ++r_;
        started_ = true;
        advance();
        return out;
    }
}

template <class F>
    requires std::is_nothrow_invocable_v<F &, std::span<const std::byte>>
result<received> stream_reader::fetch_with(std::uint64_t position, F &&copy, seconds timeout) {
    // 2 * position + 2 must not wrap, or an old item could pass for this one.
    if (s_ == nullptr || detail::current_pid() != pid_ || !detail::timeout_ok(timeout, true) ||
        position > (UINT64_MAX - 2) / 2)
        return unexpected(status::range);
    const detail::stream_state &s = *s_;
    stream_header &h = *s.hdr;
    const detail::clock::time_point deadline =
        detail::clock::now() + std::chrono::duration_cast<detail::clock::duration>(timeout);
    for (;;) {
        // Read before the check: the sender stores write_pos after it publishes, so a write_pos above position
        // means the slot held the item whole before the check, and a failed check means a later lap.
        const std::uint64_t w = detail::atomic(h.write_pos).load(std::memory_order_acquire);
        if (take(position, copy))
            return received{position, 0};
        if (w > position) {
            // A reservation in progress, abandoned or left by a dead sender ends the item write_pos - capacity
            // while write_pos stays put, so the oldest item held is at least the one after position.
            const std::uint64_t now = detail::atomic(h.write_pos).load(std::memory_order_acquire);
            const std::uint64_t oldest = now > s.capacity ? now - s.capacity : 0;
            return unexpected(error{status::not_found, 0, (std::max)(oldest, position + 1)});
        }
        if (const result<void> waited = wait_for_data(position, deadline); !waited)
            return unexpected(waited.error());
    }
}

inline result<received> stream_reader::fetch(std::uint64_t position, std::span<std::byte> out, seconds timeout) {
    if (s_ == nullptr || out.size() < s_->item_size)
        return unexpected(status::range);
    return fetch_with(
        position,
        [&](std::span<const std::byte> item) noexcept { std::memcpy(out.data(), item.data(), item.size()); },
        timeout);
}

inline result<received> stream_reader::receive(std::span<std::byte> out, seconds timeout) {
    if (s_ == nullptr || out.size() < s_->item_size)
        return unexpected(status::range);
    return receive_with(
        [&](std::span<const std::byte> item) noexcept { std::memcpy(out.data(), item.data(), item.size()); },
        timeout);
}

inline result<void> stream_reader::interrupt() {
    if (s_ == nullptr)
        return unexpected(status::range);
    return detail::interrupt_slot(s_->waiters, slot_, s_->hdr->data_word);
}

inline void stream_reader::close() noexcept {
    if (s_ == nullptr)
        return;
    detail::stream_state &s = *s_;
    stream_header &h = *s.hdr;
    // A child of fork, or an entry freed under this reader and claimed again, is left to its owner.
    if (detail::current_pid() == pid_ &&
        detail::free_entry(h, s.readers[entry_],
                           detail::owner_word::pack(pid_, gen_, detail::owner_state::owned))) {
        detail::atomic(h.readers_epoch).fetch_add(1, std::memory_order_seq_cst);
        // Only a lossless reader leaving can unblock a sender waiting for space.
        if (mode_ == read_mode::lossless)
            detail::notify_all(s.waiters, h.space_word);
    }
    detail::release_slot(s.waiters, slot_);
    s_ = nullptr;
}

} // namespace v4
} // namespace sharedbox

#endif
