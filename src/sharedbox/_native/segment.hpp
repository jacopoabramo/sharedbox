#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <sharedbox/sharedbox.hpp>

namespace sharedbox {

/// Throws std::out_of_range unless index < count.
void check_index(std::uint32_t index, std::size_t count);
/// Throws std::invalid_argument unless there is one name per field.
void check_names(const std::vector<std::string> &names, std::size_t count);
/// Throws std::invalid_argument, starting with what (such as "box 'name'"), for a spec create would refuse.
void check_metadata_spec(const std::string &what, const metadata_spec &spec);
/// The largest record Segment::read_record copies whole, and the one with_record keeps on the stack.
inline constexpr std::size_t small_record = 4096;
/// The stored bytes of field inside a copy of the record made by Segment::read_record.
std::string_view payload_view(const field_spec &field, const std::byte *record);
/// The kind of t, or else of a member of it at any depth, that this header does not know; 0 for none.
std::uint8_t unknown_member(const type_view &t);
/// Throws SchemaMismatch for status::foreign or status::layout, which open gives for a segment of another
/// format; noun, such as "stream", names what name was opened as.
[[noreturn]] void throw_format(const error &e, const std::string &name, const std::string &noun);
/// "missing", "running" or "creator_exited": whether a segment is called name and its creator still runs.
std::string segment_status_of(const std::string &name);

struct SegmentExists : std::runtime_error {
    using std::runtime_error::runtime_error;
};
struct SegmentMissing : std::runtime_error {
    using std::runtime_error::runtime_error;
};
struct SchemaMismatch : std::runtime_error {
    using std::runtime_error::runtime_error;
};
struct KindMismatch : SchemaMismatch {
    using SchemaMismatch::SchemaMismatch;
};
struct SegmentClosed : std::runtime_error {
    using std::runtime_error::runtime_error;
};
struct LockTimeout : std::runtime_error {
    using std::runtime_error::runtime_error;
};
struct NoWaiterSlot : std::runtime_error {
    using std::runtime_error::runtime_error;
};
struct MetadataFull : std::runtime_error {
    using std::runtime_error::runtime_error;
};
struct MetadataGone : std::runtime_error {
    using std::runtime_error::runtime_error;
};

using WaitHook = void *(*)();
using ResumeHook = void (*)(void *);
/// Called around a wait for another writer's lock; module.cpp releases the GIL there.
void set_wait_hooks(WaitHook before, ResumeHook after);

/// One field as Segment::read found it. bytes points into this object, so it cannot be copied.
struct FieldRead {
    FieldRead() = default;
    FieldRead(const FieldRead &) = delete;
    FieldRead &operator=(const FieldRead &) = delete;

    const field_spec *field = nullptr;
    std::uint64_t version = 0;
    std::string_view bytes;
    // Most values fit in words. Words rather than chars, so MSVC's /GS adds no stack cookie check to
    // every read. A value longer than words, and an array at any size, since its decoded value takes the
    // buffer, is read into large: a collection at the length it uses, any other kind at its stored length
    // or size; new[] leaves it uninitialised.
    std::uint64_t words[32];
    std::unique_ptr<std::byte[]> large;
};

/// The write lock on one array field, taken on a second handle of the segment with its own mapping, so the
/// field's bytes stay valid after the box is closed. end() releases the lock once; the destructor calls it if
/// nothing did. In a child created by fork, end() releases nothing: the lock is the parent's.
class FieldWriter {
public:
    FieldWriter(std::shared_ptr<handle> box, field_write write) : box_(std::move(box)), write_(write) {}
    ~FieldWriter() { end(); }
    FieldWriter(const FieldWriter &) = delete;
    FieldWriter &operator=(const FieldWriter &) = delete;

    std::span<std::byte> bytes() const { return write_.bytes; }
    /// The handle the lock was taken on; the array over bytes() keeps a copy of it.
    const std::shared_ptr<handle> &box() const { return box_; }
    void end() noexcept {
        if (!ended_.exchange(true) && pid_ == detail::current_pid())
            box_->end_write(write_);
    }

private:
    std::shared_ptr<handle> box_;
    field_write write_;
    std::atomic<bool> ended_{false};
    // The process that took the lock.
    std::uint32_t pid_ = detail::current_pid();
};

class Segment;

/// The write lock on the whole record, taken by Segment::begin_record_write on the segment's second handle as
/// FieldWriter's is, and kept across several set() calls. While it is held, the Segment's reads and writes in
/// the thread that took it throw std::runtime_error instead of waiting for it. end() counts one write of each
/// field set; abort() puts back the bytes each field held before its first set. After either, a second call of
/// either does nothing and every other call throws std::runtime_error; the destructor aborts if neither ran.
/// A copy in a child created by fork holds nothing: every call but end() and abort() throws there, and those
/// two neither put bytes back nor unlock, since the write and the lock are the parent's.
class RecordWriter {
public:
    RecordWriter(const Segment &segment, std::shared_ptr<handle> box, record_write write);
    ~RecordWriter() { abort(); }
    RecordWriter(const RecordWriter &) = delete;
    RecordWriter &operator=(const RecordWriter &) = delete;

    /// The Segment the write was taken from, which must outlive this object.
    const Segment &segment() const { return segment_; }
    /// Throws std::runtime_error once end() or abort() ran, or in another thread than the one that took the write.
    void check_live() const;
    /// The record's first byte, for payload_view(); the record holds every value set so far.
    const std::byte *record() const;
    /// Stores values, every one checked before any is stored, and keeps the bytes of each field not set before.
    void set(std::span<const value> values);
    void end() noexcept;
    void abort() noexcept;
    bool ended() const noexcept { return ended_; }

private:
    void finish(bool count) noexcept;

    const Segment &segment_;
    std::shared_ptr<handle> box_;
    record_write write_;
    // The thread_number() of the thread that took the write, and its process.
    std::uint64_t owner_;
    std::uint32_t pid_ = detail::current_pid();
    // set(), end() and abort() can race on the free-threaded build.
    std::mutex lock_;
    std::atomic<bool> ended_{false};
    // The fields set so far, in the order of their first set, and the bytes each held before it, concatenated.
    std::vector<std::uint16_t> changed_;
    std::vector<std::byte> saved_;
};

/// A named shared-memory segment holding one fixed-layout record.
class Segment {
public:
    /// values are written before any other process can attach; names label fields in error messages.
    /// Without publish, no other process can attach until publish() is called. A metadata_capacity above 0
    /// gives the box a metadata area of metadata_versions entries, whose version 1 is metadata unless that
    /// is empty.
    static std::unique_ptr<Segment>
    create(const std::string &name, const std::vector<field_spec> &fields, const std::vector<std::string> &names,
           std::uint64_t record_size, std::uint64_t schema_hash, double lock_timeout, std::uint16_t waiter_slots,
           const std::vector<std::pair<std::uint32_t, std::string>> &values, const std::string &types_table = {},
           bool publish = true, std::string_view metadata = {}, std::uint64_t metadata_capacity = 0,
           std::uint32_t metadata_versions = 64);
    /// With types_table, the segment's description table must equal it.
    static std::unique_ptr<Segment> attach(const std::string &name, const std::vector<std::string> &names,
                                           std::uint64_t schema_hash, double lock_timeout,
                                           const std::string *types_table);
    ~Segment();
    Segment(const Segment &) = delete;
    Segment &operator=(const Segment &) = delete;

    /// Reads the field's bytes and version, from one moment, into out.
    void read(std::uint32_t field, FieldRead &out) const;
    /// Copies the field's stored bytes, from one complete write, into out, which holds exactly as many bytes
    /// as the field; for an array field. Throws std::invalid_argument for another size.
    void read_into(std::uint32_t field, std::span<std::byte> out) const;
    /// The bytes in use of a list, set, dict or max_array field, its head into head and the rest into rest.
    read_value read_into(std::uint32_t field, std::span<std::byte> head, std::span<std::byte> rest) const;
    /// Takes the write lock on the segment's second handle, made on the first call, and returns the array
    /// field's bytes to fill in place; the lock wait releases the GIL as other writes do.
    std::unique_ptr<FieldWriter> begin_write(std::uint32_t field) const;
    /// Takes the write lock on the whole record, on the handle begin_write uses, until the RecordWriter ends;
    /// the Segment must outlive it.
    std::unique_ptr<RecordWriter> begin_record_write() const;
    /// Throws std::runtime_error when this thread holds a RecordWriter of this segment, whose lock any
    /// read or write here would wait for.
    void check_not_held() const;
    /// Bytes of the record, the size of the buffer read_record fills.
    std::size_t record_size() const;
    /// Copies the record, every field from one moment, into out, which holds record_size() bytes. Of a
    /// record above small_record bytes it copies only the bytes each field uses. payload_view() finds a field
    /// in it.
    void read_record(std::span<std::byte> out) const;
    std::uint32_t field_count() const;
    /// Writes values under one lock; each field index was checked against field_count() before it
    /// was narrowed into a value.
    void write(std::span<const value> values);
    /// write() of a single value.
    void write_one(std::uint32_t field, std::span<const std::byte> bytes);
    std::uint64_t version(std::uint32_t field) const;
    /// handle::attr_published for attr field; std::invalid_argument for a field that is not an attr or has no
    /// value part.
    std::uint64_t attr_published(std::uint32_t field) const;
    /// version() of every field, in field order.
    std::vector<std::uint64_t> versions() const;
    /// Lets other processes attach to a segment created without publish; throws std::invalid_argument
    /// if it is already published.
    void publish();
    /// False from create without publish until publish().
    bool published() const;
    std::uint64_t generation() const;
    /// Claims a waiter slot for this process; free it with release_waiter.
    std::uint16_t register_waiter();
    void release_waiter(std::uint16_t slot);
    /// Ends the wait in slot, of any process, or the next one if none is running.
    void interrupt(std::uint16_t slot);
    /// Whether slot is still this process's; false once it was freed under it.
    bool waiter_held(std::uint16_t slot) const;
    /// Waiter slots claimed or being claimed, counted by scanning the slots; for tests.
    std::uint32_t claimed_slots() const;
    /// Random at creation; a box made again under the same name has another.
    std::uint64_t create_id() const;
    /// The newest metadata version, 0 for none.
    std::uint64_t metadata_head() const;
    /// The length of a metadata version's document, without copying it; throws MetadataGone when the box
    /// no longer holds that version.
    std::uint32_t metadata_length(std::uint64_t version) const;
    /// The document of a metadata version; throws MetadataGone when the box no longer holds it.
    std::string read_metadata(std::uint64_t version) const;
    /// Writes values and adds doc as the next metadata version under one lock, and returns that version;
    /// writes nothing and throws MetadataFull for a box without a metadata area, std::invalid_argument
    /// for a bad value or a document the area does not take.
    std::uint64_t write(std::span<const value> values, std::string_view doc);
    /// The steps of an attribute field's request protocol, each under the write lock; arguments is the bytes of
    /// the field from its offset 48 to its answers. request_send returns the request's number; request_take
    /// returns the number of the newest request and copies its arguments, or returns 0 when it was taken already;
    /// request_answer is false when the request is not the one taken last or has an answer; serve_claim is false
    /// while another server runs.
    std::uint64_t request_send(std::uint32_t field, std::span<const std::byte> arguments);
    std::uint64_t request_take(std::uint32_t field, std::span<std::byte> arguments);
    bool request_answer(std::uint32_t field, std::uint64_t number, bool ok, std::span<const std::byte> bytes);
    /// What became of request number, without the write lock; the result or the error text goes to the start
    /// of out, which holds the larger of the result's size and 256 bytes.
    request_reply request_answer_of(std::uint32_t field, std::uint64_t number, std::span<std::byte> out,
                                    bool check_server) const;
    bool serve_claim(std::uint32_t field);
    /// handle::attr_publish for attr field: bytes holds the field from its value part on, and parts says which
    /// of its parts to write. Throws std::invalid_argument for a part the field lacks or a wrong size.
    void attr_publish(std::uint32_t field, std::uint8_t parts, std::span<const std::byte> bytes);
    void serve_release(std::uint32_t field);
    /// A heap handle with its own mapping of the segment, for a capsule. Call its release, then
    /// delete it.
    sbx_handle *export_handle() const;
    /// Returns the generation once it differs from last_generation, the slot is interrupted, or
    /// timeout seconds pass. Without a slot the call claims one for its own duration.
    std::uint64_t wait(std::uint64_t last_generation, double timeout, std::optional<std::uint16_t> slot) const;
    void force_unlock();
    /// Takes the write lock and keeps it until release_held_lock; exists for tests.
    void hold_write_lock();
    void release_held_lock();
    /// Resets per-process locks in a child created by fork(); call before any other thread starts.
    void after_fork();
    /// Detaches this handle; the segment itself stays until unlinked.
    void close();
    /// Bytes of the segment's mapping.
    std::uint64_t size() const;
    std::uint16_t major_version() const;
    std::uint16_t minor_version() const;
    bool closed() const;
    const std::string &name() const;
    /// Every field, in index order; fixed once the segment is open.
    std::span<const field_spec> fields() const;
    /// The label of every field, in index order; fixed once the segment is open.
    std::span<const std::string> field_names() const;
    /// Removes the name, like shm_unlink: existing handles keep working. A no-op on
    /// Windows, where the OS frees the segment when its last handle closes.
    static void unlink(const std::string &name);

private:
    friend class RecordWriter;
    struct Impl;
    explicit Segment(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
};

} // namespace sharedbox
