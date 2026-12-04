// The ring: every mode against one sender, the gate, waits and their wake-ups, and closing.
#include <doctest/doctest.h>
#include <sharedbox/sharedbox.hpp>

#include "stream_shape.hpp"
#include "table_builder.hpp"
#include "unique.hpp"

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <optional>
#include <string>
#include <thread>

#ifndef _WIN32
#include <sys/wait.h>
#include <unistd.h>
#endif

using namespace sharedbox;
using namespace std::chrono_literals;

namespace {

// The sanitizer build of CI passes a smaller count.
#ifdef SHAREDBOX_TEST_ROUNDS
constexpr std::uint64_t rounds = SHAREDBOX_TEST_ROUNDS;
#else
constexpr std::uint64_t rounds = 100000;
#endif

// Items of 16 u64 that all hold the item's position, so a torn copy shows as two different values.
constexpr std::uint64_t words = 16;
using item = std::array<std::uint64_t, words>;

table_builder words_array() {
    table_builder t;
    t.head(kind_array, 0, words * 8);
    t.put(dl_dtype{1, 64, 1});
    t.put(std::uint8_t{1});
    t.put(std::uint8_t{0});
    t.put(std::uint16_t{0});
    t.put(words);
    t.pad();
    return t;
}

stream make(const std::string &name, std::uint64_t capacity, std::uint32_t readers = 4) {
    const table_builder t = words_array();
    auto made = stream::create(name, t.span(), entry_of(kind_array, 0), capacity, readers, 1);
    REQUIRE(made);
    return std::move(*made);
}

result<std::uint64_t> send(stream_sender &s, std::uint64_t value, double timeout = 5.0,
                           on_full policy = on_full::wait) {
    item it;
    it.fill(value);
    return s.send(std::as_bytes(std::span{it}), seconds(timeout), policy);
}

bool whole(const item &it, std::uint64_t position) {
    for (const std::uint64_t w : it)
        if (w != position)
            return false;
    return true;
}

// Receives one item; a torn one counts as a failure.
result<received> receive(stream_reader &r, double timeout = 5.0) {
    item it{};
    result<received> got = r.receive(std::as_writable_bytes(std::span{it}), seconds(timeout));
    if (got && !whole(it, got->position))
        return sharedbox::unexpected(status::corrupt);
    return got;
}

// Fetches one item; a torn one counts as a failure.
result<received> fetch(stream_reader &r, std::uint64_t position, double timeout = 5.0) {
    item it{};
    result<received> got = r.fetch(position, std::as_writable_bytes(std::span{it}), seconds(timeout));
    if (got && !whole(it, got->position))
        return sharedbox::unexpected(status::corrupt);
    return got;
}

using clock = std::chrono::steady_clock;

stream_header &header_of(const stream &st) { return *static_cast<stream_header *>(st.base()); }

// The entry of the stream's only lossless reader.
reader_entry &lossless_entry(const stream &st) {
    const stream_header &h = header_of(st);
    auto *entries = reinterpret_cast<reader_entry *>(static_cast<std::byte *>(st.base()) + shape_of(h).readers);
    for (std::uint32_t i = 0; i < h.max_readers; ++i)
        if (detail::guard_word::from_bits(entries[i].mode).value() ==
            static_cast<std::uint8_t>(read_mode::lossless))
            return entries[i];
    FAIL("no lossless reader is open");
    return entries[0];
}

std::uint64_t release_floor(const stream &st) {
    return detail::atomic(header_of(st).release_floor).load(std::memory_order_acquire);
}

// The reader receives position 0, then the sender fills the ring with 1 to capacity, so the next send waits.
void fall_behind(const stream &st, stream_sender &sender, stream_reader &reader) {
    REQUIRE(send(sender, 0, 0.0));
    REQUIRE(receive(reader, 0.0));
    for (std::uint64_t i = 1; i <= st.capacity(); ++i)
        REQUIRE(send(sender, i, 0.0));
}

} // namespace

TEST_CASE("a lossless reader receives every position once and in order") {
    const std::string name = unique("stream-lossless");
    stream st = make(name, 4);
    auto reader = st.reader(read_mode::lossless, start_at::oldest);
    auto sender = st.sender();
    REQUIRE((reader && sender));
    std::uint64_t bad = 0;
    std::thread consumer([&] {
        for (std::uint64_t i = 0; i < rounds; ++i) {
            const auto got = receive(*reader);
            if (!got || got->position != i || got->missed != 0)
                ++bad;
        }
    });
    std::uint64_t failed = 0;
    for (std::uint64_t i = 0; i < rounds; ++i)
        if (!send(*sender, i))
            ++failed;
    consumer.join();
    CHECK(failed == 0);
    CHECK(bad == 0);
    static_cast<void>(unlink(name));
}

TEST_CASE("lossy and latest readers never return a torn item, and receive plus miss everything sent") {
    for (const read_mode mode : {read_mode::lossy, read_mode::latest}) {
        CAPTURE(static_cast<int>(mode));
        const std::string name = unique("stream-lossy");
        stream st = make(name, 4);
        auto reader = st.reader(mode, start_at::oldest);
        auto sender = st.sender();
        REQUIRE((reader && sender));
        std::uint64_t received_count = 0;
        std::uint64_t backwards = 0;
        status last_error = status::ok;
        std::thread consumer([&] {
            std::uint64_t next = 0;
            for (;;) {
                const auto got = receive(*reader);
                if (!got) {
                    last_error = got.error().code;
                    break;
                }
                if (got->position < next)
                    ++backwards;
                next = got->position + 1;
                ++received_count;
            }
        });
        std::uint64_t failed = 0;
        for (std::uint64_t i = 0; i < rounds; ++i)
            if (!send(*sender, i))
                ++failed;
        sender->close();
        consumer.join();
        CHECK(failed == 0);
        CHECK(last_error == status::ended);
        CHECK(backwards == 0);
        CHECK(received_count + reader->missed() == rounds);
        static_cast<void>(unlink(name));
    }
}

TEST_CASE("a lossy receive stops at its timeout while the sender overwrites every item during its copy") {
    const std::string name = unique("stream-chased-lossy");
    stream st = make(name, 4);
    auto reader = st.reader(read_mode::lossy, start_at::oldest);
    auto sender = st.sender();
    REQUIRE((reader && sender));
    for (std::uint64_t i = 0; i < 6; ++i)
        REQUIRE(send(*sender, i));
    // The copy runs the sender for a whole ring, so each copy is overwritten before it ends, wherever the
    // reader restarts. The count is far more than 50 ms of copies, and bounded so that a receive that
    // ignores its timeout still returns.
    std::uint64_t copies = 0;
    const auto got = reader->receive_with(
        [&](std::span<const std::byte>) noexcept {
            if (++copies <= 10'000'000)
                for (int i = 0; i < 4; ++i)
                    static_cast<void>(send(*sender, copies, 0.0));
        },
        seconds(0.05));
    CHECK((!got && got.error().code == status::timeout));
    static_cast<void>(unlink(name));
}

TEST_CASE("a lossy reader lapped several times resumes at the middle of the ring and counts the rest") {
    const std::string name = unique("stream-lapped-lossy");
    stream st = make(name, 4);
    auto reader = st.reader(read_mode::lossy, start_at::oldest);
    auto sender = st.sender();
    REQUIRE((reader && sender));
    for (std::uint64_t i = 0; i < 10; ++i)
        REQUIRE(send(*sender, i));
    // Positions 6 to 9 are in the ring; the reader gives up the older half, 6 and 7.
    for (std::uint64_t expected = 8; expected < 10; ++expected) {
        const auto got = receive(*reader);
        REQUIRE(got);
        CHECK(got->position == expected);
        CHECK(got->missed == (expected == 8 ? 8 : 0));
    }
    CHECK(reader->missed() == 8);
    const auto empty = receive(*reader, 0.0);
    CHECK((!empty && empty.error().code == status::timeout));
    REQUIRE(send(*sender, 10));
    const auto next = receive(*reader);
    REQUIRE(next);
    CHECK(next->position == 10);
    CHECK(next->missed == 0);
    static_cast<void>(unlink(name));
}

TEST_CASE("a latest reader lapped several times returns the newest item and counts the rest") {
    const std::string name = unique("stream-lapped-latest");
    stream st = make(name, 4);
    auto reader = st.reader(read_mode::latest, start_at::oldest);
    auto sender = st.sender();
    REQUIRE((reader && sender));
    for (std::uint64_t i = 0; i < 10; ++i)
        REQUIRE(send(*sender, i));
    const auto got = receive(*reader);
    REQUIRE(got);
    CHECK(got->position == 9);
    CHECK(got->missed == 9);
    const auto empty = receive(*reader, 0.0);
    CHECK((!empty && empty.error().code == status::timeout));
    for (std::uint64_t i = 10; i < 13; ++i)
        REQUIRE(send(*sender, i));
    const auto newest = receive(*reader);
    REQUIRE(newest);
    CHECK(newest->position == 12);
    CHECK(newest->missed == 2);
    static_cast<void>(unlink(name));
}

TEST_CASE("a lossless reader that keeps pace with the sender over many laps loses nothing") {
    const std::string name = unique("stream-laps-lossless");
    stream st = make(name, 4);
    auto reader = st.reader(read_mode::lossless, start_at::oldest);
    auto sender = st.sender();
    REQUIRE((reader && sender));
    std::uint64_t position = 0;
    for (std::uint64_t lap = 0; lap < 50; ++lap) {
        for (std::uint64_t i = 0; i < 4; ++i)
            REQUIRE(send(*sender, lap * 4 + i));
        for (std::uint64_t i = 0; i < 4; ++i) {
            const auto got = receive(*reader);
            REQUIRE(got);
            CHECK(got->position == position);
            CHECK(got->missed == 0);
            ++position;
        }
    }
    static_cast<void>(unlink(name));
}

TEST_CASE("an item overwritten while it is copied is discarded and counted as missed") {
    const std::string name = unique("stream-lapped");
    stream st = make(name, 2);
    auto reader = st.reader(read_mode::lossy, start_at::oldest);
    auto sender = st.sender();
    REQUIRE((reader && sender));
    REQUIRE(send(*sender, 0));
    bool lapped = false;
    item it{};
    const auto got = reader->receive_with(
        [&](std::span<const std::byte> bytes) noexcept {
            const std::size_t half = bytes.size() / 2;
            std::memcpy(it.data(), bytes.data(), half);
            if (!lapped) {
                lapped = true;
                // Positions 1 and 2: position 2 reuses the slot being copied.
                static_cast<void>(send(*sender, 1, 0.0));
                static_cast<void>(send(*sender, 2, 0.0));
            }
            std::memcpy(reinterpret_cast<std::byte *>(it.data()) + half, bytes.data() + half, bytes.size() - half);
        },
        seconds(1.0));
    REQUIRE(got);
    // Two positions behind in a ring of 2: the reader keeps the newer half, position 2.
    CHECK(got->position == 2);
    CHECK(got->missed == 2);
    CHECK(whole(it, 2));
    static_cast<void>(unlink(name));
}

TEST_CASE("a lossless reader that joins while the sender runs misses nothing after its first item") {
    const std::string name = unique("stream-join");
    stream st = make(name, 4);
    auto sender = st.sender();
    REQUIRE(sender);
    std::atomic<bool> stop{false};
    std::uint64_t failed = 0;
    std::thread producer([&] {
        for (std::uint64_t i = 0; !stop.load(); ++i)
            if (!send(*sender, i))
                ++failed;
    });
    std::uint64_t gaps = 0;
    for (std::uint64_t join = 0; join < rounds / 1000; ++join) {
        auto reader = st.reader(read_mode::lossless, start_at::oldest);
        if (!reader) {
            ++gaps;
            continue;
        }
        std::uint64_t previous = 0;
        for (int k = 0; k < 50; ++k) {
            const auto got = receive(*reader);
            if (!got || (k > 0 && got->position != previous + 1) || got->missed != 0)
                ++gaps;
            if (got)
                previous = got->position;
        }
        reader->close();
    }
    stop = true;
    producer.join();
    CHECK(failed == 0);
    CHECK(gaps == 0);
    static_cast<void>(unlink(name));
}

TEST_CASE("a stopped lossless reader blocks the sender once the ring is full, lossy and latest never do") {
    const std::string name = unique("stream-full");
    stream st = make(name, 4);
    auto lossy = st.reader(read_mode::lossy, start_at::newest);
    auto latest = st.reader(read_mode::latest, start_at::newest);
    auto sender = st.sender();
    REQUIRE((lossy && latest && sender));
    for (std::uint64_t i = 0; i < 100; ++i)
        CHECK(send(*sender, i, 0.0));
    // Starts at 99, the newest, which the ring still holds; 100 to 102 fit beside it.
    auto lossless = st.reader(read_mode::lossless, start_at::newest);
    REQUIRE(lossless);
    for (std::uint64_t i = 100; i < 103; ++i)
        CHECK(send(*sender, i, 0.0));
    const auto start = clock::now();
    const auto blocked = send(*sender, 103, 0.0);
    REQUIRE_FALSE(blocked);
    CHECK(blocked.error().code == status::timeout);
    CHECK(clock::now() - start < 50ms);
    const auto first = receive(*lossless);
    REQUIRE(first);
    CHECK(first->position == 99);
    CHECK(send(*sender, 103, 0.0));
    static_cast<void>(unlink(name));
}

TEST_CASE("a waiting receive wakes on send, and after close a reader gets what is buffered, then ended") {
    const std::string name = unique("stream-close");
    stream st = make(name, 4);
    auto reader = st.reader(read_mode::lossless, start_at::newest);
    auto sender = st.sender();
    REQUIRE((reader && sender));
    result<received> got = sharedbox::unexpected(status::ok);
    std::thread waiter([&] { got = receive(*reader); });
    std::this_thread::sleep_for(100ms);
    const auto start = clock::now();
    const auto sent = send(*sender, 0);
    waiter.join();
    CHECK(sent);
    CHECK(clock::now() - start < 1s);
    CHECK((got && got->position == 0));

    CHECK(send(*sender, 1));
    CHECK(send(*sender, 2));
    sender->close();
    CHECK(st.ended());
    CHECK(st.sender().error().code == status::ended);
    auto late = st.reader(read_mode::lossy, start_at::oldest);
    REQUIRE(late);
    for (std::uint64_t expected = 1; expected < 3; ++expected) {
        const auto next = receive(*reader);
        CHECK((next && next->position == expected));
    }
    for (std::uint64_t expected = 0; expected < 3; ++expected) {
        const auto next = receive(*late);
        CHECK((next && next->position == expected));
    }
    const auto drained = clock::now();
    CHECK(receive(*reader).error().code == status::ended);
    CHECK(receive(*late).error().code == status::ended);
    CHECK(clock::now() - drained < 1s);
    static_cast<void>(unlink(name));
}

TEST_CASE("a waiting send wakes when the lossless reader advances, and interrupt ends a wait") {
    const std::string name = unique("stream-space");
    stream st = make(name, 2);
    auto reader = st.reader(read_mode::lossless, start_at::newest);
    auto sender = st.sender();
    REQUIRE((reader && sender));
    CHECK(send(*sender, 0));
    CHECK(send(*sender, 1));
    result<std::uint64_t> sent = sharedbox::unexpected(status::ok);
    std::thread blocked([&] { sent = send(*sender, 2); });
    std::this_thread::sleep_for(100ms);
    auto start = clock::now();
    const auto first = receive(*reader);
    blocked.join();
    CHECK(first);
    CHECK(clock::now() - start < 1s);
    CHECK((sent && *sent == 2));

    CHECK(receive(*reader));
    CHECK(receive(*reader));
    result<received> got = sharedbox::unexpected(status::ok);
    std::thread waiting([&] { got = receive(*reader); });
    std::this_thread::sleep_for(100ms);
    start = clock::now();
    CHECK(reader->interrupt());
    waiting.join();
    CHECK(clock::now() - start < 1s);
    CHECK(got.error().code == status::interrupted);

    CHECK(send(*sender, 3));
    CHECK(send(*sender, 4));
    std::thread full([&] { sent = send(*sender, 5); });
    std::this_thread::sleep_for(100ms);
    CHECK(sender->interrupt());
    full.join();
    CHECK(sent.error().code == status::interrupted);
    static_cast<void>(unlink(name));
}

TEST_CASE("a second sender is busy, and a refused reader gives back its waiter slot") {
    const std::string name = unique("stream-slots");
    stream st = make(name, 4, 2);
    auto a = st.reader(read_mode::lossy, start_at::newest);
    auto b = st.reader(read_mode::lossless, start_at::newest);
    REQUIRE((a && b));
    // Each refused call claims the third waiter slot before it finds no entry.
    for (int i = 0; i < 3; ++i)
        CHECK(st.reader(read_mode::lossy, start_at::newest).error().code == status::no_slot);
    reader_info info[4];
    CHECK(st.readers(info) == 2);
    auto first = st.sender();
    REQUIRE(first);
    CHECK(st.sender_pid() == detail::current_pid());
    // Closing a frees a waiter slot, so the second sender() reaches the sender's owner word.
    a->close();
    CHECK(st.sender().error().code == status::busy);
    CHECK(st.reader(read_mode::latest, start_at::newest));
    static_cast<void>(unlink(name));
}

TEST_CASE("a send with no timeout keeps a pending interrupt for the next send") {
    const std::string name = unique("stream-nowait-interrupt");
    stream st = make(name, 2);
    auto reader = st.reader(read_mode::lossless, start_at::newest);
    auto sender = st.sender();
    REQUIRE((reader && sender));
    CHECK(send(*sender, 0));
    CHECK(send(*sender, 1));
    CHECK(sender->interrupt());
    const auto nowait = send(*sender, 2, 0.0);
    REQUIRE_FALSE(nowait);
    CHECK(nowait.error().code == status::timeout);
    const auto waited = send(*sender, 2, 1.0);
    REQUIRE_FALSE(waited);
    CHECK(waited.error().code == status::interrupted);
    static_cast<void>(unlink(name));
}

TEST_CASE("newest starts at the last item sent and oldest at the oldest still in the ring") {
    const std::string name = unique("stream-start");
    stream st = make(name, 4);
    auto empty = st.reader(read_mode::lossy, start_at::newest);
    REQUIRE(empty);
    const auto start = clock::now();
    CHECK(receive(*empty, 0.0).error().code == status::timeout);
    CHECK(clock::now() - start < 50ms);
    auto sender = st.sender();
    REQUIRE(sender);
    for (std::uint64_t i = 0; i < 3; ++i)
        CHECK(send(*sender, i));
    const auto first_of = [&](start_at where) {
        auto r = st.reader(read_mode::lossy, where);
        REQUIRE(r);
        const auto got = receive(*r);
        REQUIRE(got);
        return got->position;
    };
    CHECK(first_of(start_at::newest) == 2);
    CHECK(first_of(start_at::oldest) == 0);
    for (std::uint64_t i = 3; i < 10; ++i)
        CHECK(send(*sender, i));
    CHECK(first_of(start_at::newest) == 9);
    CHECK(first_of(start_at::oldest) == 6);
    static_cast<void>(unlink(name));
}

TEST_CASE("data_waiting and space_waiting are back to 0 after a wait that was woken, timed out or interrupted") {
    const std::string name = unique("stream-counts");
    stream st = make(name, 2);
    stream_header &h = *static_cast<stream_header *>(st.base());
    const auto waiting = [&] {
        return std::pair{detail::atomic(h.data_waiting).load(), detail::atomic(h.space_waiting).load()};
    };
    auto reader = st.reader(read_mode::lossless, start_at::newest);
    auto sender = st.sender();
    REQUIRE((reader && sender));

    CHECK(receive(*reader, 0.05).error().code == status::timeout);
    CHECK(waiting() == std::pair<std::uint32_t, std::uint32_t>{0, 0});

    std::thread woken([&] { static_cast<void>(receive(*reader)); });
    CHECK(send(*sender, 0));
    woken.join();
    CHECK(waiting() == std::pair<std::uint32_t, std::uint32_t>{0, 0});

    result<received> got = sharedbox::unexpected(status::ok);
    std::thread waiting_reader([&] { got = receive(*reader); });
    CHECK(reader->interrupt());
    waiting_reader.join();
    CHECK(got.error().code == status::interrupted);
    CHECK(waiting() == std::pair<std::uint32_t, std::uint32_t>{0, 0});

    CHECK(send(*sender, 1));
    CHECK(send(*sender, 2));
    CHECK(send(*sender, 3, 0.05).error().code == status::timeout);
    CHECK(waiting() == std::pair<std::uint32_t, std::uint32_t>{0, 0});

    std::thread blocked([&] { static_cast<void>(send(*sender, 3)); });
    CHECK(receive(*reader));
    blocked.join();
    CHECK(waiting() == std::pair<std::uint32_t, std::uint32_t>{0, 0});

    CHECK(receive(*reader));
    CHECK(receive(*reader));
    CHECK(send(*sender, 4));
    CHECK(send(*sender, 5));
    result<std::uint64_t> sent = sharedbox::unexpected(status::ok);
    std::thread full([&] { sent = send(*sender, 6); });
    CHECK(sender->interrupt());
    full.join();
    CHECK(waiting() == std::pair<std::uint32_t, std::uint32_t>{0, 0});
    static_cast<void>(unlink(name));
}

TEST_CASE("freeing the waiter slot of a reader killed inside a wait for data takes it out of data_waiting") {
    const std::string name = unique("stream-dead-sleeper");
    stream st = make(name, 2);
    stream_header &h = *static_cast<stream_header *>(st.base());
    auto *base = static_cast<std::byte *>(st.base());
    waiter_slot &s = *reinterpret_cast<waiter_slot *>(base + shape_of(h).waiters);
    // Above INT_MAX on Linux and not a multiple of 4 on Windows: no process has this pid.
    s.start = 12345;
    s.pidns = detail::current_pidns();
    s.owner = detail::owner_word::pack(0xFFFFFFF1u, 1, detail::owner_state::owned).bits();
    detail::atomic(h.data_waiting).fetch_add(1);
    // Index 0 of the stream's sleeper counts.
    s.asleep_on = detail::guard_word::pack(1, 0).bits();

    auto reader = st.reader(read_mode::lossless, start_at::newest);
    REQUIRE(reader);
    CHECK(detail::atomic(h.data_waiting).load() == 0);
    CHECK(detail::atomic(h.space_waiting).load() == 0);
    CHECK(s.asleep_on == 0);
    // The reader claimed the freed slot.
    CHECK(detail::owner_word::from_bits(s.owner).pid() == detail::current_pid());
    static_cast<void>(unlink(name));
}

TEST_CASE("freeing the waiter slot of a sender killed inside a wait for space takes it out of space_waiting") {
    const std::string name = unique("stream-dead-space-sleeper");
    stream st = make(name, 2);
    stream_header &h = *static_cast<stream_header *>(st.base());
    auto *base = static_cast<std::byte *>(st.base());
    waiter_slot &s = *reinterpret_cast<waiter_slot *>(base + shape_of(h).waiters);
    // Above INT_MAX on Linux and not a multiple of 4 on Windows: no process has this pid.
    s.start = 12345;
    s.pidns = detail::current_pidns();
    s.owner = detail::owner_word::pack(0xFFFFFFF1u, 1, detail::owner_state::owned).bits();
    detail::atomic(h.space_waiting).fetch_add(1);
    // Index 1 of the stream's sleeper counts.
    s.asleep_on = detail::guard_word::pack(1, 1).bits();

    auto reader = st.reader(read_mode::lossless, start_at::newest);
    REQUIRE(reader);
    CHECK(detail::atomic(h.space_waiting).load() == 0);
    CHECK(detail::atomic(h.data_waiting).load() == 0);
    CHECK(s.asleep_on == 0);
    // The reader claimed the freed slot.
    CHECK(detail::owner_word::from_bits(s.owner).pid() == detail::current_pid());
    static_cast<void>(unlink(name));
}

#ifndef _WIN32

namespace {

// Runs body in a child process, which leaves with _exit as a killed process would, without destructors,
// and returns its exit code.
template <class F> int in_child(F body) {
    const pid_t child = fork();
    if (child < 0)
        return -1;
    if (child == 0)
        _exit(body());
    int code = 0;
    if (waitpid(child, &code, 0) != child)
        return -1;
    return WIFEXITED(code) ? WEXITSTATUS(code) : -1;
}

} // namespace

TEST_CASE("a lossless reader whose process died stops blocking the sender") {
    const std::string name = unique("stream-dead-reader");
    stream st = make(name, 4);
    auto sender = st.sender();
    REQUIRE(sender);
    REQUIRE(in_child([&] {
                auto mine = stream::open(name, seconds(1.0));
                if (!mine)
                    _exit(1);
                auto reader = mine->reader(read_mode::lossless, start_at::newest);
                _exit(reader ? 0 : 2);
                return 3;
            }) == 0);
    for (std::uint64_t i = 0; i < 4; ++i)
        CHECK(send(*sender, i, 0.0));
    const auto start = clock::now();
    CHECK(send(*sender, 4));
    CHECK(clock::now() - start < 2s);
    CHECK(st.readers({}) == 0);
    static_cast<void>(unlink(name));
}

TEST_CASE("a sender whose process died ends the stream once what it sent is read") {
    const std::string name = unique("stream-dead-sender");
    stream st = make(name, 4);
    auto reader = st.reader(read_mode::lossless, start_at::newest);
    REQUIRE(reader);
    REQUIRE(in_child([&] {
                auto mine = stream::open(name, seconds(1.0));
                if (!mine)
                    _exit(1);
                auto sender = mine->sender();
                if (!sender || !send(*sender, 0) || !send(*sender, 1))
                    _exit(2);
                _exit(0);
                return 3;
            }) == 0);
    for (std::uint64_t expected = 0; expected < 2; ++expected) {
        const auto got = receive(*reader);
        CHECK((got && got->position == expected));
    }
    const auto start = clock::now();
    CHECK(receive(*reader).error().code == status::ended);
    CHECK(clock::now() - start < 2s);
    static_cast<void>(unlink(name));
}

TEST_CASE("a sender whose process died is replaced") {
    const std::string name = unique("stream-replace");
    stream st = make(name, 4);
    REQUIRE(in_child([&] {
                auto mine = stream::open(name, seconds(1.0));
                if (!mine)
                    _exit(1);
                auto sender = mine->sender();
                _exit(sender ? 0 : 2);
                return 3;
            }) == 0);
    auto sender = st.sender();
    CHECK(sender);
    CHECK_FALSE(st.ended());
    static_cast<void>(unlink(name));
}

TEST_CASE("a reader inherited across fork is refused in the child, which leaves its entry alone") {
    const std::string name = unique("stream-fork");
    stream st = make(name, 4);
    auto reader = st.reader(read_mode::lossless, start_at::newest);
    auto sender = st.sender();
    REQUIRE((reader && sender));
    CHECK(send(*sender, 0));
    REQUIRE(in_child([&] {
                item it{};
                const auto got = reader->receive(std::as_writable_bytes(std::span{it}), seconds(0.0));
                if (got || got.error().code != status::range)
                    _exit(1);
                reader->close();
                _exit(0);
                return 2;
            }) == 0);
    reader_info info[1];
    CHECK(st.readers(info) == 1);
    const auto got = receive(*reader);
    CHECK((got && got->position == 0));
    static_cast<void>(unlink(name));
}

#endif

namespace {

// Above INT_MAX on Linux and not a multiple of 4 on Windows: no process has this pid.
constexpr std::uint32_t no_process = 0xFFFFFFF1u;

std::span<reader_entry> entries_of(const stream &st) {
    stream_header &h = header_of(st);
    return {reinterpret_cast<reader_entry *>(static_cast<std::byte *>(st.base()) + shape_of(h).readers),
            h.max_readers};
}

detail::owner_word word_of(reader_entry &e) {
    return detail::owner_word::from_bits(detail::atomic(e.owner).load());
}

// Makes entry 0 of st look like the entry of an open lossless reader whose process has exited.
void forge_dead_lossless_reader(const stream &st) {
    reader_entry &e = entries_of(st)[0];
    const std::uint32_t gen = detail::next_gen(word_of(e).gen());
    e.start = 12345;
    e.pidns = detail::current_pidns();
    e.owner = detail::owner_word::pack(no_process, gen, detail::owner_state::owned).bits();
    detail::atomic(header_of(st).lossless_readers).fetch_add(1);
    e.mode = detail::guard_word::pack(gen, static_cast<std::uint8_t>(read_mode::lossless)).bits();
}

} // namespace

TEST_CASE("a reader entry's free abandoned after any step is finished by the next scan") {
    for (int k = 0; k <= 3; ++k) {
        CAPTURE(k);
        const std::string name = unique("stream-entry-abandoned");
        stream st = make(name, 4);
        forge_dead_lossless_reader(st);
        stream_header &h = header_of(st);
        reader_entry &e = entries_of(st)[0];
        const detail::owner_word dead = word_of(e);
        REQUIRE(detail::begin_free(detail::entry_record(e), dead));
        const auto freeing = detail::owner_word::pack(no_process, dead.gen(), detail::owner_state::freeing);
        if (k > 0)
            detail::finish_entry_free(h, e, freeing, [k](int step) noexcept { return step != k; });
        const std::uint32_t epoch = h.readers_epoch;
        detail::free_dead_entries(h, entries_of(st));

        CHECK(word_of(e).state() == detail::owner_state::free);
        CHECK(word_of(e).gen() == dead.gen());
        CHECK(e.start == 0);
        CHECK(e.pidns == detail::current_pidns());
        CHECK(e.mode == 0);
        CHECK(h.lossless_readers == (k == 1 ? 1u : 0u));
        CHECK(h.readers_epoch == epoch + 1);
        static_cast<void>(unlink(name));
    }
}

TEST_CASE("a late freer leaves a reclaimed entry alone") {
    for (int stop = 1; stop <= 3; ++stop) {
        CAPTURE(stop);
        const std::string name = unique("stream-entry-late");
        stream st = make(name, 4);
        forge_dead_lossless_reader(st);
        stream_header &h = header_of(st);
        reader_entry &e = entries_of(st)[0];
        const detail::owner_word dead = word_of(e);
        REQUIRE(detail::begin_free(detail::entry_record(e), dead));

        // The first freer stalls after step stop; meanwhile a second freer finishes the free, and this
        // process opens a lossless reader, which claims the entry.
        stream_reader reader;
        std::uint64_t owner = 0, start = 0, pidns = 0;
        std::uint32_t mode = 0;
        detail::finish_entry_free(
            h, e, detail::owner_word::pack(no_process, dead.gen(), detail::owner_state::freeing), [&](int step) {
                if (step != stop)
                    return true;
                detail::free_dead_entries(h, entries_of(st));
                auto opened = st.reader(read_mode::lossless, start_at::newest);
                CHECK(opened.has_value());
                if (opened)
                    reader = std::move(*opened);
                owner = e.owner;
                start = e.start;
                pidns = e.pidns;
                mode = e.mode;
                return true;
            });
        CHECK(word_of(e).state() == detail::owner_state::owned);
        CHECK(word_of(e).pid() == detail::current_pid());
        CHECK(word_of(e).gen() == dead.gen() + 1);
        CHECK(e.owner == owner);
        CHECK(e.start == start);
        CHECK(e.pidns == pidns);
        CHECK(e.mode == mode);
        CHECK(h.lossless_readers == 1);
        // A freer of the dead claim that passed its owner check and stalled before step 1 takes nothing back.
        CHECK(detail::take_back_mode(h, e, dead.gen()) == nullptr);
        CHECK(e.mode == mode);
        CHECK(h.lossless_readers == 1);
        reader.close();
        CHECK(word_of(e).state() == detail::owner_state::free);
        CHECK(h.lossless_readers == 0);
        static_cast<void>(unlink(name));
    }
}

TEST_CASE("a reader whose entry a scan freed before it stored its mode leaves nothing in the entry") {
    const std::string name = unique("stream-entry-lost");
    stream st = make(name, 4);
    stream_header &h = header_of(st);
    reader_entry &e = entries_of(st)[0];
    const auto claiming = detail::claim_free(detail::entry_record(e));
    REQUIRE(claiming.has_value());
    REQUIRE(detail::seal(detail::entry_record(e), *claiming));
    // A scan that judges the live claimer dead frees the entry before its mode is stored.
    REQUIRE(detail::free_entry(h, e, word_of(e)));
    CHECK_FALSE(detail::store_mode(h, e, *claiming, read_mode::lossless));
    CHECK(word_of(e).state() == detail::owner_state::free);
    CHECK(e.mode == 0);
    CHECK(h.lossless_readers == 0);
    static_cast<void>(unlink(name));
}

namespace {

detail::owner_word sender_word(const stream &st) {
    return detail::owner_word::from_bits(detail::atomic(header_of(st).sender).load());
}

// Makes the sender of st look like one whose process has exited.
void forge_dead_sender(const stream &st) {
    stream_header &h = header_of(st);
    const std::uint32_t gen = detail::next_gen(sender_word(st).gen());
    detail::atomic(h.sender_pidns).store(detail::current_pidns());
    detail::atomic(h.sender_start).store(12345);
    detail::atomic(h.sender).store(detail::owner_word::pack(no_process, gen, detail::owner_state::owned).bits());
}

// A second view of the segment st keeps mapped, for the detail functions that take one.
std::unique_ptr<detail::stream_state> state_of(const stream &st) {
    std::unique_ptr<detail::stream_state> s =
        detail::make_stream_state(st.name(), header_of(st).common.waiter_slots);
    REQUIRE(s != nullptr);
    REQUIRE(detail::bind_stream(*s, st.base(), header_of(st)) == status::ok);
    return s;
}

} // namespace

TEST_CASE("a dead sender claimed by one path is left alone by the other") {
    const std::string name = unique("stream-claim-dead");
    stream st = make(name, 4);
    auto reader = st.reader(read_mode::lossless, start_at::newest);
    REQUIRE(reader);
    forge_dead_sender(st);
    stream_header &h = header_of(st);
    const detail::owner_word dead = sender_word(st);
    SUBCASE("a reader waiting while a replacement holds its claim does not end the stream") {
        const auto claiming = detail::replace_dead_sender(*state_of(st), dead, h.sender_start);
        REQUIRE(claiming.has_value());
        CHECK(receive(*reader, 0.3).error().code == status::timeout);
        CHECK_FALSE(st.ended());
        CHECK(detail::seal(detail::sender_record(h), *claiming));
    }
    SUBCASE("a replacement while an ending is under way finishes it and gives ended") {
        REQUIRE(detail::begin_free(detail::sender_record(h), dead));
        CHECK(st.sender().error().code == status::ended);
        CHECK(st.ended());
    }
    SUBCASE("a reader waiting with a dead sender ends the stream and leaves no sender") {
        CHECK(receive(*reader, 2.0).error().code == status::ended);
        CHECK(st.ended());
        CHECK(st.sender_pid() == 0);
        CHECK(st.sender().error().code == status::ended);
    }
    SUBCASE("a replacement of a dead sender leaves the stream open") {
        auto sender = st.sender();
        REQUIRE(sender);
        CHECK_FALSE(st.ended());
        CHECK(st.sender_pid() == detail::current_pid());
        CHECK(sender_word(st).gen() == detail::next_gen(dead.gen()));
        CHECK(send(*sender, 0));
        CHECK(receive(*reader, 0.0));
    }
    static_cast<void>(unlink(name));
}

TEST_CASE("an ending abandoned after any step is finished by the next reader") {
    for (int k = 0; k <= 3; ++k) {
        CAPTURE(k);
        const std::string name = unique("stream-end-abandoned");
        stream st = make(name, 4);
        auto reader = st.reader(read_mode::lossless, start_at::oldest);
        auto sender = st.sender();
        REQUIRE((reader && sender));
        REQUIRE(send(*sender, 0));
        // The sender died between the seq store of item 0 and its write_pos store.
        stream_header &h = header_of(st);
        detail::atomic(h.write_pos).store(0);
        forge_dead_sender(st);
        const detail::owner_word dead = sender_word(st);
        REQUIRE(detail::begin_free(detail::sender_record(h), dead));
        if (k > 0)
            detail::finish_sender_free(
                *state_of(st), detail::owner_word::pack(dead.pid(), dead.gen(), detail::owner_state::freeing),
                [k](int step) noexcept { return step != k; });
        CHECK(sender_word(st).state() == detail::owner_state::freeing);

        const auto got = receive(*reader, 2.0);
        CHECK((got && got->position == 0));
        CHECK(receive(*reader, 2.0).error().code == status::ended);
        CHECK(sender_word(st).state() == detail::owner_state::ended);
        CHECK(detail::atomic(h.write_pos).load() == 1);
        CHECK(h.sender_start == 0);
        static_cast<void>(unlink(name));
    }
}

TEST_CASE("a replacement and an ending on one dead sender: exactly one wins") {
    int replaced = 0;
    int ended = 0;
    for (int round = 0; round < 200; ++round) {
        CAPTURE(round);
        const std::string name = unique("stream-end-or-replace");
        stream st = make(name, 4);
        auto reader = st.reader(read_mode::lossless, start_at::oldest);
        auto sender = st.sender();
        REQUIRE((reader && sender));
        REQUIRE(send(*sender, 0));
        stream_header &h = header_of(st);
        detail::atomic(h.write_pos).store(0);
        forge_dead_sender(st);
        const std::unique_ptr<detail::stream_state> view = state_of(st);

        std::optional<stream_sender> replacement;
        status refused = status::ok;
        std::thread ender([&] { detail::end_if_sender_died(*view); });
        std::thread replacer([&] {
            auto claimed = st.sender();
            if (claimed)
                replacement = std::move(*claimed);
            else
                refused = claimed.error().code;
        });
        ender.join();
        replacer.join();

        const detail::owner_word w = sender_word(st);
        if (replacement) {
            ++replaced;
            CHECK(w.state() == detail::owner_state::owned);
            CHECK(w.pid() == detail::current_pid());
        } else {
            ++ended;
            CHECK(refused == status::ended);
            CHECK(w.state() == detail::owner_state::ended);
        }
        CHECK(detail::atomic(h.write_pos).load() == 1);
        const auto got = receive(*reader, 0.0);
        CHECK((got && got->position == 0));
        CHECK(receive(*reader, 0.0).error().code == (replacement ? status::timeout : status::ended));
        static_cast<void>(unlink(name));
    }
    MESSAGE("rounds the replacement won: " << replaced << ", the ending won: " << ended);
}

TEST_CASE("close and sender() race without a claim on an ended stream") {
    for (int round = 0; round < 200; ++round) {
        CAPTURE(round);
        const std::string name = unique("stream-close-race");
        stream st = make(name, 4);
        auto sender = st.sender();
        REQUIRE(sender);
        status other = status::ok;
        std::thread claimer([&] {
            auto claimed = st.sender();
            other = claimed ? status::ok : claimed.error().code;
        });
        sender->close();
        CHECK(st.sender().error().code == status::ended);
        claimer.join();
        CHECK((other == status::busy || other == status::ended));
        CHECK(st.ended());
        static_cast<void>(unlink(name));
    }
}

namespace {

// Moves write_pos back to 3 after positions 0 to 3 were sent, the state between the sender's seq store and
// its write_pos store for position 3.
void rewind_write_pos(stream &st) {
    auto &h = *static_cast<stream_header *>(st.base());
    detail::atomic(h.write_pos).store(3);
}

} // namespace

TEST_CASE("a lossless reader one past write_pos waits instead of finding corruption") {
    const std::string name = unique("stream-past-write-pos");
    stream st = make(name, 4);
    auto reader = st.reader(read_mode::lossless, start_at::oldest);
    REQUIRE(reader);
    auto sender = st.sender();
    REQUIRE(sender);
    for (std::uint64_t i = 0; i < 4; ++i)
        REQUIRE(send(*sender, i));
    rewind_write_pos(st);
    for (std::uint64_t expected = 0; expected < 4; ++expected) {
        const auto got = receive(*reader);
        REQUIRE((got && got->position == expected));
    }
    CHECK(receive(*reader, 0.0).error().code == status::timeout);
    static_cast<void>(unlink(name));
}

TEST_CASE("a lossy reader one past write_pos neither repeats nor misses an item") {
    const std::string name = unique("stream-past-write-pos-lossy");
    stream st = make(name, 4);
    auto reader = st.reader(read_mode::lossy, start_at::oldest);
    REQUIRE(reader);
    auto sender = st.sender();
    REQUIRE(sender);
    for (std::uint64_t i = 0; i < 4; ++i)
        REQUIRE(send(*sender, i));
    rewind_write_pos(st);
    for (std::uint64_t expected = 0; expected < 4; ++expected) {
        const auto got = receive(*reader);
        REQUIRE((got && got->position == expected && got->missed == 0));
    }
    CHECK(receive(*reader, 0.0).error().code == status::timeout);
    detail::atomic(static_cast<stream_header *>(st.base())->write_pos).store(4);
    REQUIRE(send(*sender, 4));
    const auto next = receive(*reader);
    CHECK((next && next->position == 4 && next->missed == 0));
    static_cast<void>(unlink(name));
}

TEST_CASE("a reader one past write_pos of an ended stream gets ended") {
    const std::string name = unique("stream-past-write-pos-ended");
    stream st = make(name, 4);
    auto reader = st.reader(read_mode::lossless, start_at::oldest);
    REQUIRE(reader);
    auto sender = st.sender();
    REQUIRE(sender);
    for (std::uint64_t i = 0; i < 4; ++i)
        REQUIRE(send(*sender, i));
    rewind_write_pos(st);
    detail::atomic(header_of(st).sender).store(detail::owner_word::pack(0, 1, detail::owner_state::ended).bits());
    for (std::uint64_t expected = 0; expected < 4; ++expected) {
        const auto got = receive(*reader);
        REQUIRE((got && got->position == expected));
    }
    CHECK(receive(*reader, 0.0).error().code == status::ended);
    static_cast<void>(unlink(name));
}

TEST_CASE("a sender killed before its write_pos store has its last item completed by the claimer") {
    const std::string name = unique("stream-dead-last-publish");
    stream st = make(name, 4);
    auto behind = st.reader(read_mode::lossless, start_at::oldest);
    auto at_last = st.reader(read_mode::lossless, start_at::oldest);
    REQUIRE((behind && at_last));
    auto sender = st.sender();
    REQUIRE(sender);
    for (std::uint64_t i = 0; i < 4; ++i)
        REQUIRE(send(*sender, i));
    for (std::uint64_t i = 0; i < 3; ++i) {
        const auto got = receive(*at_last);
        REQUIRE((got && got->position == i));
    }
    rewind_write_pos(st);
    auto waiting = st.reader(read_mode::latest, start_at::newest);
    REQUIRE(waiting);
    forge_dead_sender(st);
    auto &h = *static_cast<stream_header *>(st.base());
    SUBCASE("ending the stream publishes the item, then readers get ended") {
        const auto second = receive(*waiting, 2.0);
        REQUIRE((second && second->position == 2));
        const auto third = receive(*waiting, 2.0);
        REQUIRE((third && third->position == 3));
        CHECK(receive(*waiting, 2.0).error().code == status::ended);
        const auto last = receive(*at_last, 2.0);
        REQUIRE((last && last->position == 3));
        CHECK(receive(*at_last, 2.0).error().code == status::ended);
        CHECK(detail::atomic(h.write_pos).load() == 4);
        for (std::uint64_t expected = 0; expected < 4; ++expected) {
            const auto got = receive(*behind);
            REQUIRE((got && got->position == expected));
        }
        CHECK(receive(*behind, 2.0).error().code == status::ended);
    }
    SUBCASE("a replacement continues after the item, which readers receive once") {
        auto next = st.sender();
        REQUIRE(next);
        CHECK(detail::atomic(h.write_pos).load() == 4);
        for (std::uint64_t expected = 0; expected < 4; ++expected) {
            const auto got = receive(*behind);
            REQUIRE((got && got->position == expected));
        }
        const auto position = send(*next, 4);
        REQUIRE(position);
        CHECK(*position == 4);
        const auto fifth = receive(*behind);
        CHECK((fifth && fifth->position == 4));
        const auto last = receive(*at_last);
        REQUIRE((last && last->position == 3));
        const auto after = receive(*at_last);
        CHECK((after && after->position == 4));
    }
    static_cast<void>(unlink(name));
}

TEST_CASE("a slot filled in place reaches readers once published, and an abandoned one never does") {
    const std::string name = unique("stream-begin");
    stream st = make(name, 4);
    auto reader = st.reader(read_mode::lossless, start_at::oldest);
    auto sender = st.sender();
    REQUIRE((reader && sender));
    auto slot = sender->begin(seconds(1.0));
    REQUIRE(slot);
    REQUIRE(slot->size() == words * 8);
    item filled;
    filled.fill(~std::uint64_t{0});
    std::memcpy(slot->data(), filled.data(), slot->size());
    sender->abandon();
    CHECK(receive(*reader, 0.0).error().code == status::timeout);
    CHECK(st.write_position() == 0);
    slot = sender->begin(seconds(1.0));
    REQUIRE(slot);
    filled.fill(0);
    std::memcpy(slot->data(), filled.data(), slot->size());
    const auto position = sender->publish();
    REQUIRE(position);
    CHECK(*position == 0);
    const auto got = receive(*reader);
    CHECK((got && got->position == 0));
    static_cast<void>(unlink(name));
}

TEST_CASE("a sender holding a reservation refuses another, and publish needs one") {
    const std::string name = unique("stream-begin-busy");
    stream st = make(name, 4);
    auto sender = st.sender();
    REQUIRE(sender);
    REQUIRE(sender->begin(seconds(1.0)));
    CHECK(sender->begin(seconds(0.0)).error().code == status::busy);
    CHECK(send(*sender, 0).error().code == status::busy);
    sender->abandon();
    CHECK(sender->publish().error().code == status::range);
    CHECK(send(*sender, 0));
    static_cast<void>(unlink(name));
}

TEST_CASE("closing a sender that holds a reservation ends the stream after what it published") {
    const std::string name = unique("stream-close-reserved");
    stream st = make(name, 4);
    auto reader = st.reader(read_mode::lossless, start_at::oldest);
    auto sender = st.sender();
    REQUIRE((reader && sender));
    REQUIRE(send(*sender, 0));
    REQUIRE(sender->begin(seconds(1.0)));
    sender->close();
    const auto first = receive(*reader);
    CHECK((first && first->position == 0));
    CHECK(receive(*reader, 1.0).error().code == status::ended);
    static_cast<void>(unlink(name));
}

TEST_CASE("a sender that died holding a reservation leaves only what it published") {
    const std::string name = unique("stream-dead-reserved");
    stream st = make(name, 4);
    auto reader = st.reader(read_mode::lossless, start_at::oldest);
    auto sender = st.sender();
    REQUIRE((reader && sender));
    REQUIRE(send(*sender, 0));
    REQUIRE(sender->begin(seconds(1.0)));
    forge_dead_sender(st);
    SUBCASE("readers end after the published item") {
        const auto first = receive(*reader);
        CHECK((first && first->position == 0));
        CHECK(receive(*reader, 2.0).error().code == status::ended);
    }
    SUBCASE("a replacement writes the reserved position") {
        auto next = st.sender();
        REQUIRE(next);
        const auto position = send(*next, 1);
        REQUIRE(position);
        CHECK(*position == 1);
        for (std::uint64_t expected = 0; expected < 2; ++expected) {
            const auto got = receive(*reader);
            CHECK((got && got->position == expected));
        }
    }
    static_cast<void>(unlink(name));
}

TEST_CASE("readers never receive a slot the sender abandoned") {
    const std::string name = unique("stream-abandon-race");
    stream st = make(name, 4);
    auto lossy = st.reader(read_mode::lossy, start_at::oldest);
    auto lossless = st.reader(read_mode::lossless, start_at::oldest);
    auto sender = st.sender();
    REQUIRE((lossy && lossless && sender));
    std::uint64_t published = 0;
    for (std::uint64_t i = 0; i < rounds; ++i)
        published += i % 3 != 0;
    std::atomic<bool> done{false};
    std::uint64_t torn = 0;
    std::uint64_t wrong = 0;
    std::thread watcher([&] {
        while (!done.load()) {
            const auto got = receive(*lossy, 0.01);
            if (!got && got.error().code != status::timeout)
                ++torn;
        }
    });
    std::thread consumer([&] {
        for (std::uint64_t expected = 0; expected < published; ++expected) {
            const auto got = receive(*lossless);
            if (!got || got->position != expected)
                ++wrong;
        }
    });
    std::uint64_t failed = 0;
    item filled;
    for (std::uint64_t i = 0; i < rounds; ++i) {
        auto slot = sender->begin(seconds(5.0));
        if (!slot) {
            ++failed;
            continue;
        }
        filled.fill(~std::uint64_t{0});
        std::memcpy(slot->data(), filled.data(), slot->size());
        if (i % 3 == 0) {
            sender->abandon();
            continue;
        }
        filled.fill(st.write_position());
        std::memcpy(slot->data(), filled.data(), slot->size());
        if (!sender->publish())
            ++failed;
    }
    consumer.join();
    done.store(true);
    watcher.join();
    CHECK(failed == 0);
    CHECK(wrong == 0);
    CHECK(torn == 0);
    static_cast<void>(unlink(name));
}

TEST_CASE("a release lets a held sender send and the reader resumes at the newest item") {
    const std::string name = unique("stream-release");
    stream st = make(name, 4);
    auto reader = st.reader(read_mode::lossless, start_at::newest);
    auto sender = st.sender();
    REQUIRE((reader && sender));
    fall_behind(st, *sender, *reader);
    const auto sent = send(*sender, 5, 0.0, on_full::release);
    REQUIRE(sent);
    CHECK(*sent == 5);
    CHECK(release_floor(st) == 2);
    CHECK(reader->missed() == 0);
    const auto released = receive(*reader);
    REQUIRE_FALSE(released);
    CHECK(released.error().code == status::released);
    CHECK(reader->missed() == 4);
    const auto next = receive(*reader);
    CHECK((next && next->position == 5 && next->missed == 0));
    CHECK(send(*sender, 6, 0.0));
    static_cast<void>(unlink(name));
}

TEST_CASE("a send under the wait policy still times out") {
    const std::string name = unique("stream-release-wait");
    stream st = make(name, 4);
    auto reader = st.reader(read_mode::lossless, start_at::newest);
    auto sender = st.sender();
    REQUIRE((reader && sender));
    fall_behind(st, *sender, *reader);
    const auto sent = send(*sender, 5, 0.0);
    REQUIRE_FALSE(sent);
    CHECK(sent.error().code == status::timeout);
    CHECK(release_floor(st) == 0);
    const auto next = receive(*reader);
    CHECK((next && next->position == 1));
    static_cast<void>(unlink(name));
}

TEST_CASE("a release send passes a lossless reader that never marked itself") {
    const std::string name = unique("stream-release-unmarked");
    stream st = make(name, 4);
    auto reader = st.reader(read_mode::lossless, start_at::newest);
    auto sender = st.sender();
    REQUIRE((reader && sender));
    std::memset(reinterpret_cast<std::byte *>(&lossless_entry(st)) + offsetof(reader_entry, reserved), 0,
                sizeof(reader_entry) - offsetof(reader_entry, reserved));
    fall_behind(st, *sender, *reader);
    const auto sent = send(*sender, 5, 0.05, on_full::release);
    REQUIRE(sent);
    CHECK(release_floor(st) == 2);
    const auto released = receive(*reader);
    REQUIRE_FALSE(released);
    CHECK(released.error().code == status::released);
    CHECK(reader->missed() == 4);
    static_cast<void>(unlink(name));
}

TEST_CASE("an interrupt during a release wait releases nothing") {
    const std::string name = unique("stream-release-interrupt");
    stream st = make(name, 4);
    auto reader = st.reader(read_mode::lossless, start_at::newest);
    auto sender = st.sender();
    REQUIRE((reader && sender));
    fall_behind(st, *sender, *reader);
    bool interrupted = false;
    std::thread interrupter([&] {
        std::this_thread::sleep_for(100ms);
        interrupted = sender->interrupt().has_value();
    });
    const auto sent = send(*sender, 5, 2.0, on_full::release);
    interrupter.join();
    CHECK(interrupted);
    REQUIRE_FALSE(sent);
    CHECK(sent.error().code == status::interrupted);
    CHECK(release_floor(st) == 0);
    static_cast<void>(unlink(name));
}

TEST_CASE("an item overwritten during its copy reports the release in the same call") {
    const std::string name = unique("stream-release-copy");
    stream st = make(name, 4);
    auto reader = st.reader(read_mode::lossless, start_at::newest);
    auto sender = st.sender();
    REQUIRE((reader && sender));
    fall_behind(st, *sender, *reader);
    bool overwritten = false;
    const auto got = reader->receive_with(
        [&](std::span<const std::byte>) noexcept {
            // Sends from inside the copy on purpose, which the receive_with contract forbids, so that
            // position 5 overwrites the slot of position 1 while it is copied.
            if (!overwritten)
                overwritten = send(*sender, 5, 0.0, on_full::release).has_value();
        },
        seconds(1.0));
    CHECK(overwritten);
    REQUIRE_FALSE(got);
    CHECK(got.error().code == status::released);
    CHECK(reader->missed() == 4);
    CHECK(reader->position() == 5);
    static_cast<void>(unlink(name));
}

TEST_CASE("a reader released before its first item is told") {
    const std::string name = unique("stream-release-first");
    stream st = make(name, 4);
    auto reader = st.reader(read_mode::lossless, start_at::newest);
    auto sender = st.sender();
    REQUIRE((reader && sender));
    for (std::uint64_t i = 0; i < 5; ++i)
        REQUIRE(send(*sender, i, 0.0, on_full::release));
    CHECK(release_floor(st) == 1);
    const auto released = receive(*reader);
    REQUIRE_FALSE(released);
    CHECK(released.error().code == status::released);
    CHECK(reader->missed() == 4);
    const auto next = receive(*reader);
    CHECK((next && next->position == 4));
    static_cast<void>(unlink(name));
}

TEST_CASE("a failed copy above the floor is still corrupt") {
    const std::string name = unique("stream-release-corrupt");
    stream st = make(name, 4);
    auto reader = st.reader(read_mode::lossless, start_at::newest);
    auto sender = st.sender();
    REQUIRE((reader && sender));
    fall_behind(st, *sender, *reader);
    REQUIRE(send(*sender, 5, 0.0, on_full::release));
    CHECK(receive(*reader).error().code == status::released);
    REQUIRE(receive(*reader));
    REQUIRE(send(*sender, 6, 0.0));
    const stream_header &h = header_of(st);
    std::byte *slot = static_cast<std::byte *>(st.base()) + shape_of(h).slots + 6 % h.capacity * h.slot_size;
    detail::atomic(*reinterpret_cast<std::uint64_t *>(slot)).store(2 * (6 + h.capacity) + 2);
    const auto got = receive(*reader);
    REQUIRE_FALSE(got);
    CHECK(got.error().code == status::corrupt);
    static_cast<void>(unlink(name));
}

TEST_CASE("a reader opened at the oldest item after a release starts at the floor") {
    const std::string name = unique("stream-release-oldest");
    stream st = make(name, 4);
    auto reader = st.reader(read_mode::lossless, start_at::newest);
    auto sender = st.sender();
    REQUIRE((reader && sender));
    fall_behind(st, *sender, *reader);
    REQUIRE(sender->begin(seconds(0), on_full::release));
    CHECK(release_floor(st) == 2);
    CHECK(st.write_position() == 5);
    // write_pos - capacity is 1, whose slot the reservation is writing.
    auto late = st.reader(read_mode::lossless, start_at::oldest);
    REQUIRE(late);
    CHECK(late->position() == 2);
    const auto first = receive(*late);
    CHECK((first && first->position == 2));
    sender->abandon();
    static_cast<void>(unlink(name));
}

TEST_CASE("a released reader resumes at the floor when it read write_pos before a later release") {
    const std::string name = unique("stream-release-stale");
    stream st = make(name, 4);
    auto reader = st.reader(read_mode::lossless, start_at::newest);
    auto sender = st.sender();
    REQUIRE((reader && sender));
    fall_behind(st, *sender, *reader);
    // The receive reads write_pos 5 before the second take; a sender that went on releasing meanwhile can
    // leave the floor above write_pos - 1. That interleaving cannot be staged with the receive_with
    // callback, which runs before the read of write_pos, so the floor and the slot of position 1 are forged.
    stream_header &h = header_of(st);
    detail::atomic(h.release_floor).store(7, std::memory_order_release);
    std::byte *slot = static_cast<std::byte *>(st.base()) + shape_of(h).slots + 1 * h.slot_size;
    detail::atomic(*reinterpret_cast<std::uint64_t *>(slot)).store(2 * 5 + 2);
    const auto released = receive(*reader);
    REQUIRE_FALSE(released);
    CHECK(released.error().code == status::released);
    CHECK(reader->position() == 7);
    CHECK(reader->missed() == 6);
    const auto next = receive(*reader, 0.0);
    REQUIRE_FALSE(next);
    CHECK(next.error().code == status::timeout);
    static_cast<void>(unlink(name));
}

TEST_CASE("fetch waits for an item sent later and leaves the cursor alone") {
    const std::string name = unique("stream-fetch-wait");
    stream st = make(name, 4);
    auto reader = st.reader(read_mode::lossy, start_at::oldest);
    auto sender = st.sender();
    REQUIRE((reader && sender));
    REQUIRE(send(*sender, 0));
    result<received> got = sharedbox::unexpected(status::ok);
    std::thread waiter([&] { got = fetch(*reader, 2); });
    std::this_thread::sleep_for(100ms);
    REQUIRE(send(*sender, 1));
    REQUIRE(send(*sender, 2));
    waiter.join();
    CHECK((got && got->position == 2 && got->missed == 0));
    CHECK(reader->position() == 0);
    CHECK(reader->missed() == 0);
    const auto next = receive(*reader, 0.0);
    CHECK((next && next->position == 0));
    static_cast<void>(unlink(name));
}

TEST_CASE("fetch with a timeout of 0 on an item not sent yet times out") {
    const std::string name = unique("stream-fetch-timeout");
    stream st = make(name, 4);
    auto reader = st.reader(read_mode::lossy, start_at::oldest);
    auto sender = st.sender();
    REQUIRE((reader && sender));
    REQUIRE(send(*sender, 0));
    CHECK(fetch(*reader, 1, 0.0).error().code == status::timeout);
    static_cast<void>(unlink(name));
}

TEST_CASE("fetch of an overwritten item gives not_found with the oldest position") {
    const std::string name = unique("stream-fetch-gone");
    stream st = make(name, 2);
    auto reader = st.reader(read_mode::lossy, start_at::oldest);
    auto sender = st.sender();
    REQUIRE((reader && sender));
    for (std::uint64_t i = 0; i < 5; ++i)
        REQUIRE(send(*sender, i));
    const auto gone = fetch(*reader, 1, 0.0);
    REQUIRE_FALSE(gone);
    CHECK(gone.error().code == status::not_found);
    CHECK(gone.error().found == 3);
    const auto kept = fetch(*reader, 3, 0.0);
    CHECK((kept && kept->position == 3));
    static_cast<void>(unlink(name));
}

TEST_CASE("fetch of an item overwritten during the copy gives not_found") {
    const std::string name = unique("stream-fetch-lapped");
    stream st = make(name, 2);
    auto reader = st.reader(read_mode::lossy, start_at::oldest);
    auto sender = st.sender();
    REQUIRE((reader && sender));
    REQUIRE(send(*sender, 0));
    bool lapped = false;
    item it{};
    const auto got = reader->fetch_with(
        0,
        [&](std::span<const std::byte> bytes) noexcept {
            const std::size_t half = bytes.size() / 2;
            std::memcpy(it.data(), bytes.data(), half);
            if (!lapped) {
                lapped = true;
                // Position 2 reuses the slot being copied.
                static_cast<void>(send(*sender, 1, 0.0));
                static_cast<void>(send(*sender, 2, 0.0));
            }
            std::memcpy(reinterpret_cast<std::byte *>(it.data()) + half, bytes.data() + half, bytes.size() - half);
        },
        seconds(1.0));
    REQUIRE_FALSE(got);
    CHECK(got.error().code == status::not_found);
    CHECK(got.error().found == 1);
    CHECK(reader->missed() == 0);
    static_cast<void>(unlink(name));
}

TEST_CASE("fetch beyond the last item of an ended stream gives ended, and an overwritten one not_found") {
    const std::string name = unique("stream-fetch-ended");
    stream st = make(name, 2);
    auto reader = st.reader(read_mode::lossy, start_at::oldest);
    auto sender = st.sender();
    REQUIRE((reader && sender));
    for (std::uint64_t i = 0; i < 4; ++i)
        REQUIRE(send(*sender, i));
    sender->close();
    const auto start = clock::now();
    CHECK(fetch(*reader, 4).error().code == status::ended);
    CHECK(clock::now() - start < 1s);
    CHECK(fetch(*reader, 0).error().code == status::not_found);
    const auto last = fetch(*reader, 3);
    CHECK((last && last->position == 3));
    static_cast<void>(unlink(name));
}

TEST_CASE("interrupt ends a waiting fetch") {
    const std::string name = unique("stream-fetch-interrupt");
    stream st = make(name, 4);
    auto reader = st.reader(read_mode::lossy, start_at::oldest);
    auto sender = st.sender();
    REQUIRE((reader && sender));
    result<received> got = sharedbox::unexpected(status::ok);
    std::thread waiter([&] { got = fetch(*reader, 5); });
    std::this_thread::sleep_for(100ms);
    REQUIRE(reader->interrupt());
    waiter.join();
    CHECK(got.error().code == status::interrupted);
    static_cast<void>(unlink(name));
}

TEST_CASE("fetch waits through a reservation and an abandoned one") {
    const std::string name = unique("stream-fetch-reserved");
    stream st = make(name, 4);
    auto reader = st.reader(read_mode::lossy, start_at::oldest);
    auto sender = st.sender();
    REQUIRE((reader && sender));
    REQUIRE(send(*sender, 0));
    REQUIRE(sender->begin(seconds(0)));
    CHECK(fetch(*reader, 1, 0.0).error().code == status::timeout);
    sender->abandon();
    CHECK(fetch(*reader, 1, 0.0).error().code == status::timeout);
    REQUIRE(send(*sender, 1));
    const auto got = fetch(*reader, 1, 0.0);
    CHECK((got && got->position == 1));
    static_cast<void>(unlink(name));
}

TEST_CASE("fetch refuses a position whose seq would wrap") {
    const std::string name = unique("stream-fetch-wrap");
    stream st = make(name, 4);
    auto reader = st.reader(read_mode::lossy, start_at::oldest);
    auto sender = st.sender();
    REQUIRE((reader && sender));
    // Slot 0 now holds seq 2, which 2 * position + 2 wraps to for position 2**63.
    REQUIRE(send(*sender, 0));
    CHECK(fetch(*reader, (UINT64_MAX - 2) / 2 + 1, 0.0).error().code == status::range);
    CHECK(fetch(*reader, std::uint64_t{1} << 63, 0.0).error().code == status::range);
    static_cast<void>(unlink(name));
}

TEST_CASE("fetch of an item a held reservation overwrites reports an oldest above it") {
    const std::string name = unique("stream-fetch-held");
    stream st = make(name, 2);
    auto reader = st.reader(read_mode::lossy, start_at::oldest);
    auto sender = st.sender();
    REQUIRE((reader && sender));
    REQUIRE(send(*sender, 0));
    REQUIRE(send(*sender, 1));
    // Position 2 takes slot 0, whose odd seq now ends item 0 while write_pos is still 2.
    REQUIRE(sender->begin(seconds(0)));
    const auto held = fetch(*reader, 0, 0.0);
    REQUIRE_FALSE(held);
    CHECK(held.error().code == status::not_found);
    CHECK(held.error().found == 1);
    sender->abandon();
    const auto abandoned = fetch(*reader, 0, 0.0);
    REQUIRE_FALSE(abandoned);
    CHECK(abandoned.error().found == 1);
    const auto kept = fetch(*reader, 1, 0.0);
    CHECK((kept && kept->position == 1));
    static_cast<void>(unlink(name));
}
