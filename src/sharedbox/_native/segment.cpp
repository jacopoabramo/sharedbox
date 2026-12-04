#include "segment.hpp"

#include <sharedbox/sharedbox.hpp>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <iterator>
#include <limits>
#include <memory>
#include <mutex>
#include <new>
#include <optional>
#include <shared_mutex>
#include <span>
#include <system_error>
#include <thread>

#if defined(_MSC_VER)
#define SEGMENT_NOINLINE __declspec(noinline)
#else
#define SEGMENT_NOINLINE __attribute__((noinline))
#endif

namespace sharedbox {
namespace {

void check_lock_timeout(double lock_timeout) {
    if (!(std::isfinite(lock_timeout) && lock_timeout > 0 && lock_timeout <= max_timeout))
        throw std::invalid_argument("lock_timeout must be finite and in (0, 86400]");
}

void check_values(const std::vector<field_spec> &fields, std::span<const value> values) {
    for (const value &v : values) {
        check_index(v.field, fields.size());
        const field_spec &f = fields[v.field];
        const bool max_array = f.kind == kind_max_array;
        const bool shorter_ok = detail::prefixed(f.kind) || detail::is_collection(f.kind) || max_array;
        if (shorter_ok ? v.bytes.size() > f.capacity : v.bytes.size() != f.capacity)
            throw std::invalid_argument("value for field " + std::to_string(v.field) + " is " +
                                        std::to_string(v.bytes.size()) + " bytes; the field holds " +
                                        std::to_string(f.capacity));
        if (max_array && v.bytes.size() < 64)
            throw std::invalid_argument("value for field " + std::to_string(v.field) + " is " +
                                        std::to_string(v.bytes.size()) +
                                        " bytes; a max_array value starts with a 64-byte shape line");
    }
}

// Segment has no type table, so it cannot tell which max_array value breaks its shape line: the first one in
// a refused write is named.
void check_max_arrays(const std::vector<field_spec> &fields, std::span<const value> values) {
    for (const value &v : values)
        if (fields[v.field].kind == kind_max_array)
            throw std::invalid_argument("value for field " + std::to_string(v.field) +
                                        " does not match its shape line, which must give the number of element "
                                        "bytes that follow it");
}

std::span<const std::byte> bytes_of(std::string_view s) { return std::as_bytes(std::span(s.data(), s.size())); }

std::atomic<std::uint64_t> threads_numbered{0};

// A number above 0 for the calling thread, which no other thread of the process is ever given.
std::uint64_t thread_number() noexcept {
    thread_local const std::uint64_t number = threads_numbered.fetch_add(1, std::memory_order_relaxed) + 1;
    return number;
}

WaitHook before_wait = []() -> void * { return nullptr; };
ResumeHook after_wait = [](void *) {};

// The message for a creator whose pid cannot be checked from here, or nullopt when it can.
std::optional<std::string> foreign_creator(const common_header &h, const std::string &taken) {
#ifndef _WIN32
    // A pid means something only inside its namespace: with either namespace unknown (0), or a
    // real mismatch, there is nothing safe to say about whether the creator is still running.
    const std::uint64_t own_pidns = detail::current_pidns();
    if (h.creator_pidns == 0 || own_pidns == 0)
        return taken;
    if (h.creator_pidns != own_pidns)
        return taken + "; it was created in another pid or time namespace, such as another container";
#else
    static_cast<void>(h);
    static_cast<void>(taken);
#endif
    return std::nullopt;
}

// Line 0 of a segment whose creator has not published it yet. The creator fields are written before
// magic, but this reads them without waiting for magic and without the lock, so a creator still
// writing them can only make the message less precise.
std::optional<common_header> unpublished_header(const std::string &name) {
    detail::backoff no_wait(0);
    result<detail::os_mapping> map = detail::map_open(name, no_wait);
    if (!map)
        return std::nullopt;
    return detail::copy_common(map->base());
}

// The Python layer labels fields "Class.field", so the first label names the class to unlink through.
std::string exists_message(const std::string &name, const std::vector<std::string> &names) {
    const std::string taken = "a segment named '" + name + "' already exists";
#ifndef _WIN32
    const std::string::size_type dot = names.empty() ? std::string::npos : names[0].rfind('.');
    const std::string unlink = dot == std::string::npos ? "unlink('" + name + "') on its class"
                                                        : names[0].substr(0, dot) + ".unlink('" + name + "')";
#else
    static_cast<void>(names);
#endif
    const result<common_header> seen = inspect(name);
    if (!seen) {
        if (seen.error().code != status::not_found)
            return taken;
        // Zero creator fields mean shared memory made by other software.
        if (const std::optional<common_header> creating = unpublished_header(name);
            creating && creating->creator_pid != 0) {
            if (std::optional<std::string> foreign = foreign_creator(*creating, taken))
                return *foreign;
            if (detail::process_alive(creating->creator_pid, creating->creator_start))
                return taken + "; it is being created by pid " + std::to_string(creating->creator_pid) +
                       ", which is still running; wait for it or use another name";
        }
#ifdef _WIN32
        // A Windows name exists only while some process holds a handle to it, and it may name an
        // object of another kind, so there is nothing to remove.
        return taken + "; it holds no published box, and a process (possibly this one) still has it open; "
                       "the name is freed when every handle to it is closed";
#else
        return taken + "; it holds no published box, so it may be left over from a crash during create, and " +
               unlink + " removes it";
#endif
    }
    if (detail::kind_name(seen->magic).empty())
        return taken;
    if (std::optional<std::string> foreign = foreign_creator(*seen, taken))
        return *foreign;
    if (detail::process_alive(seen->creator_pid, seen->creator_start))
        return taken + "; its creator, pid " + std::to_string(seen->creator_pid) + ", is still running";
#ifdef _WIN32
    return taken + "; its creator, pid " + std::to_string(seen->creator_pid) +
           ", is no longer running, but a process (possibly this one) still has it open; the name is freed "
           "when every handle to it is closed";
#else
    return taken + "; its creator, pid " + std::to_string(seen->creator_pid) +
           ", is no longer running, so it is probably left over from a crash, and " + unlink + " removes it";
#endif
}

// kind names what the caller opened: "box", or "segment" where it may be either kind.
[[noreturn]] void throw_status(const error &e, const std::string &name, const std::string &kind = "box") {
#ifdef _WIN32
    const std::error_category &category = std::system_category();
#else
    const std::error_category &category = std::generic_category();
#endif
    switch (e.code) {
    case status::exists:
        throw SegmentExists("a segment named '" + name + "' already exists");
    case status::not_found:
        throw SegmentMissing("no segment named '" + name + "'");
    case status::corrupt:
        throw SchemaMismatch("segment '" + name + "' has a corrupt header");
    case status::unsupported:
        throw SchemaMismatch("segment '" + name + "' holds a value of kind " + std::to_string(e.found) +
                             ", which this sharedbox does not read; a newer sharedbox may have created it");
    case status::kind_mismatch:
        throw KindMismatch("'" + name + "' is a " + std::string(detail::kind_name(e.found)) + ", not a box");
    case status::range:
        throw std::invalid_argument(kind + " '" + name + "': a field, size or name is out of range");
    case status::os:
        throw std::system_error(e.os, category, kind + " '" + name + "'");
    default:
        throw std::runtime_error(kind + " '" + name + "': sharedbox.hpp returned " +
                                 std::to_string(static_cast<int>(e.code)));
    }
}

} // namespace

// The kind of a member of t, at any depth, that this header does not know; 0 for none.
std::uint8_t unknown_member(const type_view &t) {
    if (!t.holds_unknown())
        return 0;
    for (std::uint16_t i = 0; i < t.count(); ++i) {
        const type_view m = t.member(i);
        if (!detail::kind_known(m.kind()))
            return m.kind();
        if (const std::uint8_t kind = unknown_member(m); kind != 0)
            return kind;
    }
    return 0;
}

std::string layout_message(const std::string &what, std::uint64_t found) {
    if (found >> 16 == 1)
        return what + " was created by sharedbox 0.12 or earlier, which this release cannot open";
    return what + " has format " + std::to_string(found >> 16) + "." + std::to_string(found & 0xFFFF) +
           "; this sharedbox reads format " + std::to_string(layout_major);
}

std::string segment_status_of(const std::string &name) {
    const result<segment_state> state = segment_status(name);
    if (!state) {
        if (state.error().code == status::layout)
            throw SchemaMismatch(layout_message("segment '" + name + "'", state.error().found));
        throw_status(state.error(), name, "segment");
    }
    switch (*state) {
    case segment_state::missing:
        return "missing";
    case segment_state::running:
        return "running";
    case segment_state::creator_exited:
        break;
    }
    return "creator_exited";
}

void check_index(std::uint32_t index, std::size_t count) {
    if (index >= count)
        throw std::out_of_range("field index " + std::to_string(index) + " is out of range");
}

void check_names(const std::vector<std::string> &names, std::size_t count) {
    if (names.size() != count)
        throw std::invalid_argument("got " + std::to_string(names.size()) + " field names for " +
                                    std::to_string(count) + " fields");
}

void check_metadata_spec(const std::string &what, const metadata_spec &spec) {
    if (detail::plan_metadata(spec))
        return;
    const std::uint64_t longest = detail::max_metadata_document(detail::round_up(spec.capacity, 8));
    if (spec.capacity != 0 && spec.capacity <= UINT32_MAX && spec.initial.size() > longest)
        throw std::invalid_argument(what + ": the metadata document is " + std::to_string(spec.initial.size()) +
                                    " bytes; a metadata_capacity of " + std::to_string(spec.capacity) +
                                    " takes at most " + std::to_string(longest));
    throw std::invalid_argument(what + ": metadata_capacity " + std::to_string(spec.capacity) +
                                " with metadata_versions " + std::to_string(spec.versions) +
                                " does not make a metadata area");
}

std::string_view payload_view(const field_spec &field, const std::byte *record) {
    const std::span<const std::byte> bytes = detail::payload(field, record);
    return {reinterpret_cast<const char *>(bytes.data()), bytes.size()};
}

void set_wait_hooks(WaitHook before, ResumeHook after) {
    before_wait = before;
    after_wait = after;
}

struct Segment::Impl {
    std::string name;
    handle box;
    // The handle's checked field table, in the form codec.cpp takes.
    std::vector<field_spec> fields;
    std::vector<std::string> names;
    std::size_t record_size = 0;
    double lock_timeout = default_lock_timeout;
    std::atomic<bool> closed{false};
    // close() can race any other call on every build, since lock waits release the GIL and the
    // free-threaded build has none; it takes this exclusively.
    mutable std::shared_mutex lifetime;
    // The even seq hold_write_lock took the lock from, for release_held_lock.
    std::uint64_t held = 0;
    // The thread_number() of the thread whose RecordWriter holds the lock, 0 when none holds it. Reads and
    // writes in that thread would wait for the lock it holds.
    std::atomic<std::uint64_t> holder{0};
    // The handle writing locks on, made once by writer_handle(); the arrays it hands out keep a copy.
    mutable std::mutex writer_lock;
    mutable std::shared_ptr<handle> writer;

    // Called once the handle is open, to take what the rest of this file reads from it.
    void bind() {
        fields.reserve(box.field_count());
        for (std::uint16_t i = 0; i < box.field_count(); ++i)
            fields.push_back(box.field(i));
        record_size = box.record_size();
        static_cast<void>(box.set_lock_timeout(seconds(lock_timeout)));
        box.set_wait_hooks(before_wait, after_wait);
        // close() sets closed before it waits for the calls inside the box, so a call waiting for a
        // lock ends at once and close() does not wait out its lock timeout.
        box.set_wait_cancel(&closed);
    }

    [[noreturn]] void fail(const error &e) const {
        // A wait that close() ended reports a timeout; the box is closed, which is what the caller is told.
        if (e.code == status::lock_timeout && closed.load())
            throw SegmentClosed("box '" + name + "' is closed");
        if (e.code == status::lock_timeout)
            throw LockTimeout("box '" + name + "' is locked by pid " + std::to_string(box.writer_pid()) +
                              "; call force_unlock() if that process is gone");
        if (e.code == status::no_slot)
            throw NoWaiterSlot("all " + std::to_string(box.waiter_slots()) + " waiter slots of box '" + name +
                               "' are in use");
        throw_status(e, name);
    }

    // A metadata read that found no such version, reclaimed or never added, raises MetadataGone.
    [[noreturn]] void fail_metadata(const error &e, std::uint64_t version) const {
        if (e.code == status::not_found)
            throw MetadataGone("box '" + name + "' no longer holds metadata version " + std::to_string(version) +
                               ", or never did");
        fail(e);
    }

    template <class T> T check(result<T> &&got) const {
        if (!got)
            fail(got.error());
        if constexpr (!std::is_void_v<T>)
            return *std::move(got);
    }

    void check_not_held() const {
        if (const std::uint64_t h = holder.load(std::memory_order_relaxed); h != 0 && h == thread_number())
            [[unlikely]]
            throw std::runtime_error("box '" + name +
                                     "' is locked by this thread in a locked() block; use the block's object");
    }

    void check_open() const {
        if (closed)
            throw SegmentClosed("box '" + name + "' is closed");
    }

    // A second handle on the segment with its own mapping, so the arrays writing hands out stay valid after
    // close(). Made once and reused: a new mapping per call faulted in every page the caller filled.
    std::shared_ptr<handle> writer_handle() const {
        std::lock_guard hold(writer_lock);
        if (writer == nullptr) {
            writer = std::make_shared<handle>(check(box.duplicate()));
            // duplicate() copies the lock timeout but not the wait hooks.
            writer->set_wait_hooks(before_wait, after_wait);
            writer->set_wait_cancel(&closed);
        }
        return writer;
    }

    // Never blocks while close() holds or waits for the lock: close() may be waiting for a
    // thread that released the GIL inside a lock wait and needs it back before it can leave,
    // so a caller holding the GIL that blocked here would never be let through.
    std::shared_lock<std::shared_mutex> enter() const {
        std::shared_lock guard(lifetime, std::try_to_lock);
        while (!guard.owns_lock()) {
            check_open();
            std::this_thread::yield();
            guard.try_lock();
        }
        check_open();
        return guard;
    }

    const field_spec &field(std::uint32_t index) const {
        check_index(index, fields.size());
        return fields[index];
    }

    // An attr field reads from its value part on, without its request part. The write count is read first, so
    // a publish that lands between the two leaves a count older than the value, and a watcher then reads
    // the field once more rather than miss the publish.
    void read_attr(std::uint16_t f, FieldRead &out) const {
        const std::uint32_t at = box.attr_value_at(f);
        out.version = box.version(f);
        if (at == detail::attr_absent) {
            out.bytes = {};
            return;
        }
        const std::size_t size = fields[f].capacity - at;
        std::byte *buf = reinterpret_cast<std::byte *>(out.words);
        if (size > sizeof out.words) {
            out.large.reset(new std::byte[size]);
            buf = out.large.get();
        }
        check(box.attr_read(f, {buf, size}));
        out.bytes = {reinterpret_cast<const char *>(buf), size};
    }

    // A described field: a list, set or dict copies its used slots, a large value runs the wait hooks
    // around its copy, anything else is read whole.
    void read_described(std::uint16_t f, FieldRead &out) const {
        const field_spec &field = fields[f];
        if (field.kind == kind_attr)
            return read_attr(f, out);
        const std::size_t size = field.capacity;
        std::byte *buf = reinterpret_cast<std::byte *>(out.words);
        // A collection or a max_array usually uses far less than its capacity, so it is read into words
        // first and gets a heap buffer only at the length it reports.
        if (detail::is_collection(field.kind) || field.kind == kind_max_array) {
            read_value got = check(box.read_used(f, {buf, sizeof out.words}));
            std::size_t held = sizeof out.words;
            while (got.len > held) {
                held = got.len;
                out.large.reset(new std::byte[held]);
                buf = out.large.get();
                got = check(box.read_used(f, {buf, held}));
            }
            out.bytes = {reinterpret_cast<const char *>(buf), got.len};
            out.version = got.version;
            return;
        }
        // An array is read straight into the heap buffer its decoded value then owns.
        if (size > sizeof out.words || field.kind == kind_array) {
            out.large.reset(new std::byte[size]);
            buf = out.large.get();
        }
        read_value got{};
        if (size >= detail::large_copy)
            got = check(box.read_large(f, {buf, size}));
        else
            got = check(box.read(f, {buf, size}));
        out.bytes = {reinterpret_cast<const char *>(buf), got.len};
        out.version = got.version;
    }

    // A value longer than out.words, read again at its stored length until it fits. A function of its
    // own: inlined into Segment::read, this loop made MSVC pass the int path's values through the stack.
    SEGMENT_NOINLINE void read_long(std::uint16_t f, std::size_t len, FieldRead &out) const {
        read_value got{len, 0};
        std::size_t size = 0;
        do {
            size = got.len;
            out.large.reset(new std::byte[size]);
            got = check(box.read(f, {out.large.get(), size}));
        } while (got.len > size);
        out.bytes = {reinterpret_cast<const char *>(out.large.get()), got.len};
        out.version = got.version;
    }

    // Every value's index is checked; the caller holds enter()'s guard.
    void write(std::span<const value> values) {
        std::size_t total = 0;
        for (const value &v : values)
            total += v.bytes.size();
        const result<void> written = total >= detail::large_copy ? box.write_large(values, seconds(lock_timeout))
                                                                 : box.write(values, seconds(lock_timeout));
        // write checks the values too; this finds which one, for the message.
        if (!written && written.error().code == status::range) {
            check_values(fields, values);
            check_max_arrays(fields, values);
        }
        check(result<void>(written));
    }
};

Segment::Segment(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}

Segment::~Segment() {
    try {
        close();
    } catch (...) {
    }
}

std::unique_ptr<Segment> Segment::create(const std::string &name, const std::vector<field_spec> &fields,
                                         const std::vector<std::string> &names, std::uint64_t record_size,
                                         std::uint64_t schema_hash, double lock_timeout,
                                         std::uint16_t waiter_slots,
                                         const std::vector<std::pair<std::uint32_t, std::string>> &values,
                                         const std::string &types_table, bool publish, std::string_view metadata,
                                         std::uint64_t metadata_capacity, std::uint32_t metadata_versions) {
    check_lock_timeout(lock_timeout);
    const metadata_spec spec{bytes_of(metadata), metadata_capacity, metadata_versions};
    check_metadata_spec("box '" + name + "'", spec);
    if (fields.empty() || fields.size() > max_fields)
        throw std::invalid_argument("a box needs between 1 and 256 fields");
    check_names(names, fields.size());
    if (record_size > std::numeric_limits<std::uint32_t>::max())
        throw std::invalid_argument("record_size " + std::to_string(record_size) + " is too large");
    std::vector<value> initial;
    initial.reserve(values.size());
    for (const auto &[index, bytes] : values) {
        // Checked before the narrowing cast, which would otherwise turn index 65536 into field 0.
        check_index(index, fields.size());
        initial.push_back({static_cast<std::uint16_t>(index), bytes_of(bytes)});
    }
    // Checked here for a message that names the field. A described field's capacity here is its
    // description's offset, not its size, and kinds 6 to 11 are always encoded at their exact size;
    // the header checks both.
    for (const value &v : initial)
        if (const auto kind = fields[v.field].kind; kind <= kind_ref || detail::prefixed(kind))
            check_values(fields, {&v, 1});

    auto impl = std::make_unique<Impl>();
    impl->name = name;
    impl->names = names;
    impl->lock_timeout = lock_timeout;
    const auto size = static_cast<std::uint32_t>(record_size);
    result<handle> made = detail::create_impl(name, fields, size, schema_hash, waiter_slots, initial,
                                              bytes_of(types_table), spec, publish);
    if (!made && made.error().code == status::exists)
        throw SegmentExists(exists_message(name, names));
    impl->box = impl->check(std::move(made));
    impl->bind();
    return std::unique_ptr<Segment>(new Segment(std::move(impl)));
}

std::unique_ptr<Segment> Segment::attach(const std::string &name, const std::vector<std::string> &names,
                                         std::uint64_t schema_hash, double lock_timeout,
                                         const std::string *types_table) {
    check_lock_timeout(lock_timeout);
    auto impl = std::make_unique<Impl>();
    impl->name = name;
    impl->names = names;
    impl->lock_timeout = lock_timeout;
    // A creator that has not published the box within 1 s is not coming back.
    result<handle> opened = handle::open(name, seconds((std::min)(lock_timeout, 1.0)));
    if (!opened && opened.error().code == status::foreign)
        throw SchemaMismatch("segment '" + name +
                             "' was made by another version of sharedbox or is not a sharedbox segment");
    if (!opened && opened.error().code == status::layout)
        throw SchemaMismatch(layout_message("segment '" + name + "'", opened.error().found));
    impl->box = impl->check(std::move(opened));
    // The header opens a value holding a kind it does not know as opaque bytes, which this module cannot convert.
    for (std::uint16_t i = 0; i < impl->box.field_count(); ++i)
        if (const std::uint8_t kind = unknown_member(impl->box.field_type(i)); kind != 0)
            throw_status({status::unsupported, 0, kind}, name);
    if (impl->box.schema_hash() != schema_hash)
        throw SchemaMismatch("segment '" + name + "' was created by a different class");
    if (types_table != nullptr) {
        const std::span<const std::byte> stored = impl->box.types_table();
        if (stored.size() != types_table->size() ||
            std::memcmp(stored.data(), types_table->data(), stored.size()) != 0)
            throw SchemaMismatch("segment '" + name + "' was created by a class whose field types differ");
    }
    // The schema hash covers the field count, so only a damaged header gets here with another one.
    if (names.size() != impl->box.field_count())
        throw SchemaMismatch("segment '" + name + "' has " + std::to_string(impl->box.field_count()) +
                             " fields, the class declares " + std::to_string(names.size()));
    // The header opens a field of a kind it does not know; this module can neither convert nor
    // check its value.
    for (std::uint16_t i = 0; i < impl->box.field_count(); ++i)
        if (!detail::kind_known(impl->box.field(i).kind))
            throw SchemaMismatch("segment '" + name + "' has a field of kind " +
                                 std::to_string(impl->box.field(i).kind) + ", which this version cannot read");
    impl->bind();
    return std::unique_ptr<Segment>(new Segment(std::move(impl)));
}

void Segment::read(std::uint32_t index, FieldRead &out) const {
    auto guard = impl_->enter();
    impl_->check_not_held();
    out.field = &impl_->field(index);
    const auto f = static_cast<std::uint16_t>(index);
    if (detail::described(out.field->kind)) [[unlikely]]
        return impl_->read_described(f, out);
    const read_value got = impl_->check(impl_->box.read(f, std::as_writable_bytes(std::span(out.words))));
    if (got.len > sizeof out.words) [[unlikely]]
        return impl_->read_long(f, got.len, out);
    out.bytes = {reinterpret_cast<const char *>(out.words), got.len};
    out.version = got.version;
}

void Segment::read_into(std::uint32_t index, std::span<std::byte> out) const {
    auto guard = impl_->enter();
    impl_->check_not_held();
    const field_spec &field = impl_->field(index);
    if (out.size() != field.capacity)
        throw std::invalid_argument("box '" + impl_->name + "': field " + std::to_string(index) + " holds " +
                                    std::to_string(field.capacity) + " bytes, not " + std::to_string(out.size()));
    const auto f = static_cast<std::uint16_t>(index);
    if (out.size() >= detail::large_copy)
        impl_->check(impl_->box.read_large(f, out));
    else
        impl_->check(impl_->box.read(f, out));
}

read_value Segment::read_into(std::uint32_t index, std::span<std::byte> head, std::span<std::byte> rest) const {
    auto guard = impl_->enter();
    impl_->check_not_held();
    impl_->field(index);
    return impl_->check(impl_->box.read_used(static_cast<std::uint16_t>(index), head, rest));
}

std::unique_ptr<FieldWriter> Segment::begin_write(std::uint32_t index) const {
    auto guard = impl_->enter();
    impl_->check_not_held();
    impl_->field(index);
    std::shared_ptr<handle> box = impl_->writer_handle();
    const field_write write =
        impl_->check(box->begin_write(static_cast<std::uint16_t>(index), seconds(impl_->lock_timeout)));
    return std::make_unique<FieldWriter>(std::move(box), write);
}

std::unique_ptr<RecordWriter> Segment::begin_record_write() const {
    auto guard = impl_->enter();
    impl_->check_not_held();
    std::shared_ptr<handle> box = impl_->writer_handle();
    const record_write write = impl_->check(box->begin_record_write(seconds(impl_->lock_timeout)));
    return std::make_unique<RecordWriter>(*this, std::move(box), write);
}

void Segment::check_not_held() const { impl_->check_not_held(); }

RecordWriter::RecordWriter(const Segment &segment, std::shared_ptr<handle> box, record_write write)
    : segment_(segment), box_(std::move(box)), write_(write), owner_(thread_number()) {
    segment_.impl_->holder.store(owner_, std::memory_order_relaxed);
}

void RecordWriter::check_live() const {
    if (ended_)
        throw std::runtime_error("the locked() block has ended");
    if (pid_ != detail::current_pid())
        throw std::runtime_error("the locked() block was entered before fork and belongs to the parent process");
    if (owner_ != thread_number())
        throw std::runtime_error("the locked() block belongs to another thread");
}

const std::byte *RecordWriter::record() const {
    check_live();
    return box_->held_bytes(write_, 0).data() - segment_.impl_->fields[0].offset;
}

void RecordWriter::set(std::span<const value> values) {
    std::lock_guard hold(lock_);
    check_live();
    const std::size_t fields = changed_.size();
    const std::size_t bytes = saved_.size();
    try {
        for (const value &v : values) {
            if (std::find(changed_.begin(), changed_.end(), v.field) != changed_.end())
                continue;
            const std::span<const std::byte> held = box_->held_bytes(write_, v.field);
            saved_.insert(saved_.end(), held.begin(), held.end());
            changed_.push_back(v.field);
        }
        const result<void> written = box_->write_held(write_, values);
        const Segment::Impl &impl = *segment_.impl_;
        // write_held checks the values too; this finds which one, for the message.
        if (!written && written.error().code == status::range) {
            check_values(impl.fields, values);
            check_max_arrays(impl.fields, values);
        }
        impl.check(result<void>(written));
    } catch (...) {
        // Nothing was stored, so a field first set here keeps no saved bytes and counts no write.
        changed_.resize(fields);
        saved_.resize(bytes);
        throw;
    }
}

void RecordWriter::end() noexcept { finish(true); }

void RecordWriter::abort() noexcept { finish(false); }

void RecordWriter::finish(bool count) noexcept {
    std::lock_guard hold(lock_);
    if (ended_.exchange(true))
        return;
    // Cleared only while it is still this writer's: after a force_unlock another writer can hold the lock
    // and the mark before this one ends.
    std::uint64_t own = owner_;
    segment_.impl_->holder.compare_exchange_strong(own, 0, std::memory_order_relaxed);
    // In a child created by fork the write is the parent's: putting bytes back would undo what the parent
    // wrote, and unlocking would release the lock the parent still holds.
    if (pid_ != detail::current_pid())
        return;
    if (count && !changed_.empty()) {
        box_->end_record_write(write_, changed_);
    } else {
        std::size_t at = 0;
        for (const std::uint16_t field : changed_) {
            const std::span<std::byte> held = box_->held_bytes(write_, field);
            std::memcpy(held.data(), saved_.data() + at, held.size());
            at += held.size();
        }
        box_->abort_record_write(write_);
    }
}

std::size_t Segment::record_size() const { return impl_->record_size; }

void Segment::read_record(std::span<std::byte> out) const {
    auto guard = impl_->enter();
    impl_->check_not_held();
    // One copy of a small record costs less than a walk over its fields; a larger one is mostly room
    // that its strings and collections do not use.
    if (out.size() > small_record)
        impl_->check(impl_->box.read_record_used(out));
    else
        impl_->check(impl_->box.read_record(out));
}

std::uint32_t Segment::field_count() const { return static_cast<std::uint32_t>(impl_->fields.size()); }

void Segment::write(std::span<const value> values) {
    auto guard = impl_->enter();
    impl_->check_not_held();
    impl_->write(values);
}

void Segment::write_one(std::uint32_t index, std::span<const std::byte> bytes) {
    auto guard = impl_->enter();
    impl_->check_not_held();
    check_index(index, impl_->fields.size());
    const value one{static_cast<std::uint16_t>(index), bytes};
    impl_->write({&one, 1});
}

std::uint64_t Segment::attr_published(std::uint32_t index) const {
    auto guard = impl_->enter();
    impl_->check_not_held();
    impl_->field(index);
    auto got = impl_->box.attr_published(static_cast<std::uint16_t>(index));
    if (!got && got.error().code == status::range)
        throw std::invalid_argument("field " + std::to_string(index) + " is not an Attr with a value");
    return impl_->check(std::move(got));
}

std::uint64_t Segment::version(std::uint32_t index) const {
    auto guard = impl_->enter();
    impl_->field(index);
    return impl_->box.version(static_cast<std::uint16_t>(index));
}

std::vector<std::uint64_t> Segment::versions() const {
    auto guard = impl_->enter();
    std::vector<std::uint64_t> out(impl_->fields.size());
    for (std::size_t i = 0; i < out.size(); ++i)
        out[i] = impl_->box.version(static_cast<std::uint16_t>(i));
    return out;
}

bool Segment::published() const {
    auto guard = impl_->enter();
    return detail::atomic(static_cast<header *>(impl_->box.base())->common.magic)
               .load(std::memory_order_acquire) == box_magic;
}

void Segment::publish() {
    auto guard = impl_->enter();
    if (!impl_->box.publish())
        throw std::invalid_argument("box '" + impl_->name + "' is already published");
}

std::uint64_t Segment::generation() const {
    auto guard = impl_->enter();
    return impl_->box.generation();
}

std::uint64_t Segment::wait(std::uint64_t last_generation, double timeout,
                            std::optional<std::uint16_t> slot) const {
    if (!(std::isfinite(timeout) && timeout >= 0 && timeout <= max_timeout))
        throw std::invalid_argument("timeout must be finite and in [0, 86400]");
    auto guard = impl_->enter();
    const std::uint16_t held = slot ? *slot : impl_->check(impl_->box.register_waiter());
    const result<wake> woken = impl_->box.wait(held, last_generation, seconds(timeout));
    if (!slot)
        impl_->box.release_waiter(held);
    if (!woken && woken.error().code == status::range)
        throw std::invalid_argument("waiter slot " + std::to_string(held) + " is not held by this box");
    if (!woken && woken.error().code != status::timeout)
        impl_->fail(woken.error());
    return impl_->box.generation();
}

std::uint16_t Segment::register_waiter() {
    auto guard = impl_->enter();
    return impl_->check(impl_->box.register_waiter());
}

void Segment::release_waiter(std::uint16_t slot) {
    auto guard = impl_->enter();
    impl_->box.release_waiter(slot);
}

void Segment::interrupt(std::uint16_t slot) {
    auto guard = impl_->enter();
    if (slot >= impl_->box.waiter_slots())
        throw std::invalid_argument("waiter slot " + std::to_string(slot) + " is out of range");
    impl_->check(impl_->box.interrupt(slot));
}

bool Segment::waiter_held(std::uint16_t slot) const {
    auto guard = impl_->enter();
    return impl_->box.waiter_held(slot);
}

std::uint32_t Segment::claimed_slots() const {
    auto guard = impl_->enter();
    const handle &box = impl_->box;
    detail::waiter_table view;
    view.slots = reinterpret_cast<waiter_slot *>(static_cast<std::byte *>(box.base()) +
                                                 detail::slots_offset(box.field_count()));
    view.count = box.waiter_slots();
    return detail::claimed_slots(view);
}

std::uint64_t Segment::create_id() const {
    auto guard = impl_->enter();
    return impl_->box.create_id();
}

std::uint64_t Segment::metadata_head() const {
    auto guard = impl_->enter();
    return impl_->box.metadata_head();
}

std::uint32_t Segment::metadata_length(std::uint64_t version) const {
    auto guard = impl_->enter();
    const result<std::uint32_t> length = impl_->box.metadata_length(version);
    if (!length)
        impl_->fail_metadata(length.error(), version);
    return *length;
}

std::string Segment::read_metadata(std::uint64_t version) const {
    auto guard = impl_->enter();
    const result<std::uint32_t> length = impl_->box.metadata_length(version);
    if (!length)
        impl_->fail_metadata(length.error(), version);
    std::string out(*length, char{});
    const result<std::uint32_t> read = impl_->box.read_metadata(version, std::as_writable_bytes(std::span(out)));
    if (!read)
        impl_->fail_metadata(read.error(), version);
    return out;
}

std::uint64_t Segment::write(std::span<const value> values, std::string_view doc) {
    auto guard = impl_->enter();
    impl_->check_not_held();
    std::size_t total = doc.size();
    for (const value &v : values)
        total += v.bytes.size();
    const seconds timeout(impl_->lock_timeout);
    const result<std::uint64_t> added = total >= detail::large_copy
                                            ? impl_->box.write_large(values, bytes_of(doc), timeout)
                                            : impl_->box.write(values, bytes_of(doc), timeout);
    if (added)
        return *added;
    if (added.error().code == status::metadata_full)
        throw MetadataFull(
            "box '" + impl_->name +
            "' has no metadata area; give its class a metadata_capacity, or create it with metadata");
    if (added.error().code == status::range) {
        // A bad value is named first; what is left is the document.
        check_values(impl_->fields, values);
        throw std::invalid_argument(
            "box '" + impl_->name + "': the metadata document is " + std::to_string(doc.size()) +
            " bytes, more than its metadata area takes, about a third of metadata_capacity");
    }
    impl_->fail(added.error());
}

std::uint64_t Segment::request_send(std::uint32_t index, std::span<const std::byte> arguments) {
    auto guard = impl_->enter();
    impl_->check_not_held();
    check_index(index, impl_->fields.size());
    return impl_->check(
        impl_->box.request_send(static_cast<std::uint16_t>(index), arguments, seconds(impl_->lock_timeout)));
}

std::uint64_t Segment::request_take(std::uint32_t index, std::span<std::byte> arguments) {
    auto guard = impl_->enter();
    impl_->check_not_held();
    check_index(index, impl_->fields.size());
    return impl_->check(
        impl_->box.request_take(static_cast<std::uint16_t>(index), arguments, seconds(impl_->lock_timeout)));
}

bool Segment::request_answer(std::uint32_t index, std::uint64_t number, bool ok,
                             std::span<const std::byte> bytes) {
    auto guard = impl_->enter();
    impl_->check_not_held();
    check_index(index, impl_->fields.size());
    const result<void> answered = impl_->box.request_answer(static_cast<std::uint16_t>(index), number, ok, bytes,
                                                            seconds(impl_->lock_timeout));
    if (!answered && answered.error().code == status::ended)
        return false;
    impl_->check(result<void>(answered));
    return true;
}

request_reply Segment::request_answer_of(std::uint32_t index, std::uint64_t number, std::span<std::byte> out,
                                         bool check_server) const {
    auto guard = impl_->enter();
    impl_->check_not_held();
    check_index(index, impl_->fields.size());
    return impl_->check(
        impl_->box.request_answer_of(static_cast<std::uint16_t>(index), number, out, check_server));
}

void Segment::attr_publish(std::uint32_t index, std::uint8_t parts, std::span<const std::byte> bytes) {
    auto guard = impl_->enter();
    impl_->check_not_held();
    check_index(index, impl_->fields.size());
    impl_->check(
        impl_->box.attr_publish(static_cast<std::uint16_t>(index), parts, bytes, seconds(impl_->lock_timeout)));
}

bool Segment::serve_claim(std::uint32_t index) {
    auto guard = impl_->enter();
    impl_->check_not_held();
    check_index(index, impl_->fields.size());
    const result<void> claimed =
        impl_->box.serve_claim(static_cast<std::uint16_t>(index), seconds(impl_->lock_timeout));
    if (!claimed && claimed.error().code == status::busy)
        return false;
    impl_->check(result<void>(claimed));
    return true;
}

void Segment::serve_release(std::uint32_t index) {
    auto guard = impl_->enter();
    impl_->check_not_held();
    check_index(index, impl_->fields.size());
    impl_->check(impl_->box.serve_release(static_cast<std::uint16_t>(index), seconds(impl_->lock_timeout)));
}

sbx_handle *Segment::export_handle() const {
    auto guard = impl_->enter();
    sbx_handle *out = std::move(impl_->check(impl_->box.duplicate())).to_capsule();
    if (out == nullptr)
        throw std::bad_alloc();
    return out;
}

void Segment::force_unlock() {
    auto guard = impl_->enter();
    impl_->check(impl_->box.force_unlock());
}

void Segment::hold_write_lock() {
    auto guard = impl_->enter();
    impl_->check_not_held();
    impl_->held = impl_->check(impl_->box.lock(seconds(impl_->lock_timeout)));
}

void Segment::release_held_lock() {
    auto guard = impl_->enter();
    impl_->box.unlock(impl_->held);
}

void Segment::after_fork() {
    // A thread of the parent may have held the lock at fork time; that thread does not exist in
    // the child, so the lock would never be released. The old one is overwritten, not destroyed,
    // because destroying a held mutex is undefined.
    new (&impl_->lifetime) std::shared_mutex();
    // The same holds for the lock around making the writing handle.
    new (&impl_->writer_lock) std::mutex();
    // A locked() block open at the fork is the parent's; this process holds no lock.
    impl_->holder.store(0, std::memory_order_relaxed);
}

void Segment::close() {
    // Flip the flag before taking the lock: libstdc++'s shared_mutex lets new readers
    // overtake a waiting writer, so a steady stream of readers could starve this lock
    // forever otherwise. check_open() now rejects every caller that arrives after this.
    if (impl_->closed.exchange(true))
        return;
    std::unique_lock guard(impl_->lifetime);
    impl_->box = handle();
    // Arrays writing handed out keep their own copy; this one would keep the segment mapped until the
    // Segment is collected.
    impl_->writer.reset();
}

void Segment::unlink(const std::string &name) {
    const result<void> removed = sharedbox::unlink(name);
    if (removed)
        return;
    if (removed.error().code == status::not_found)
        throw SegmentMissing("no segment named '" + name + "'");
    if (removed.error().code == status::os)
        throw std::system_error(removed.error().os, std::generic_category(),
                                "cannot unlink segment '" + name + "'");
    throw_status(removed.error(), name);
}

std::uint64_t Segment::size() const {
    auto guard = impl_->enter();
    return impl_->box.size();
}

std::uint16_t Segment::major_version() const {
    auto guard = impl_->enter();
    return impl_->box.major_version();
}

std::uint16_t Segment::minor_version() const {
    auto guard = impl_->enter();
    return impl_->box.minor_version();
}

bool Segment::closed() const { return impl_->closed; }

const std::string &Segment::name() const { return impl_->name; }

std::span<const field_spec> Segment::fields() const { return impl_->fields; }

std::span<const std::string> Segment::field_names() const { return impl_->names; }

} // namespace sharedbox
