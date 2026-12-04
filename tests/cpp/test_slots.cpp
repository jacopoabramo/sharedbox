// Freeing the waiter slot of an exited process: both sides must know their pid namespace, a free cut short
// after any step is finished by the next scan, a freer that runs late changes nothing once the slot is
// claimed again, and an owner that died inside a wait leaves the sleepers count as it was before that wait.
#include <doctest/doctest.h>
#include <sharedbox/sharedbox.hpp>

#include "unique.hpp"

#include <chrono>
#include <cstddef>
#include <optional>
#include <thread>

#ifndef _WIN32
#include <sys/wait.h>
#include <unistd.h>
#endif

using sharedbox::handle;
using sharedbox::detail::atomic;
using sharedbox::detail::guard_word;
using sharedbox::detail::owner_state;
using sharedbox::detail::owner_word;

namespace {

// Above INT_MAX on Linux and not a multiple of 4 on Windows: no process has this pid.
constexpr std::uint32_t no_process = 0xFFFFFFF1u;

#ifndef _WIN32
// The pid of a child that has exited and been reaped.
std::uint32_t dead_pid() {
    const pid_t child = fork();
    if (child == 0)
        _exit(0);
    waitpid(child, nullptr, 0);
    return static_cast<std::uint32_t>(child);
}
#endif

sharedbox::waiter_slot &slot_0(const handle &h) {
    auto *base = static_cast<std::byte *>(h.base());
    const std::size_t fields = h.field_count();
    const std::size_t counts = (128 + 16 * fields + 63) / 64 * 64;
    return *reinterpret_cast<sharedbox::waiter_slot *>(base + counts + 64 * fields);
}

// A second process's view of the slot table of h.
struct view {
    sharedbox::detail::waiter_table table;

    explicit view(const handle &h) {
        table.slots = &slot_0(h);
        table.base = static_cast<std::byte *>(h.base());
        table.sleeper_counts = {offsetof(sharedbox::header, sleepers), 0};
        table.count = h.waiter_slots();
    }
};

std::uint32_t claimed(const handle &h) { return sharedbox::detail::claimed_slots(view(h).table); }

std::uint32_t &sleepers(const handle &h) { return static_cast<sharedbox::header *>(h.base())->sleepers; }

owner_word word_of(const sharedbox::waiter_slot &s) { return owner_word::from_bits(atomic(s.owner).load()); }

sharedbox::detail::owned_record record_of(sharedbox::waiter_slot &s) { return {s.owner, s.start, s.pidns}; }

#ifndef _WIN32
// Makes slot 0 look owned by an exited process that recorded pidns.
void fake_dead_owner(const handle &h, std::uint64_t pidns) {
    sharedbox::waiter_slot &s = slot_0(h);
    s.start = 12345;
    s.pidns = pidns;
    s.owner = owner_word::pack(dead_pid(), word_of(s).gen() + 1, owner_state::owned).bits();
}

// Registers a waiter, which first frees dead slots, and says whether slot 0 was freed.
bool registering_frees_slot_0(handle &h) {
    const auto slot = h.register_waiter();
    CHECK(slot.has_value());
    const bool freed = slot && *slot == 0;
    if (slot)
        h.release_waiter(*slot);
    sharedbox::waiter_slot &s = slot_0(h);
    if (word_of(s).state() != owner_state::free) {
        s.owner = owner_word::pack(0, word_of(s).gen(), owner_state::free).bits();
        s.start = 0;
        s.pidns = 0;
    }
    return freed;
}
#endif

// Makes slot 0 look owned by an exited process killed inside a wait that added 1 to the sleepers count
// and stored guard value in asleep_on.
void fake_dead_sleeper(const handle &h, std::uint8_t value) {
    sharedbox::waiter_slot &s = slot_0(h);
    s.start = 12345;
    s.pidns = sharedbox::detail::current_pidns();
    s.owner = owner_word::pack(no_process, 1, owner_state::owned).bits();
    atomic(sleepers(h)).fetch_add(1);
    s.asleep_on = guard_word::pack(1, value).bits();
}

// Starts a wait in slot 0 of h on another thread and returns once the wait has stored its guard word.
std::thread wait_in_slot_0(handle &h) {
    std::thread waiting([&h] { static_cast<void>(h.wait(0, h.generation(), sharedbox::seconds(10.0))); });
    const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (atomic(slot_0(h).asleep_on).load() == 0 && std::chrono::steady_clock::now() < limit)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    CHECK(atomic(slot_0(h).asleep_on).load() != 0);
    return waiting;
}

} // namespace

TEST_CASE("owner_word packs and unpacks") {
    using sharedbox::detail::next_gen;
    const owner_word w = owner_word::pack(4194303, 16777215, owner_state::freeing);
    CHECK(w.pid() == 4194303);
    CHECK(w.gen() == 16777215);
    CHECK(w.state() == owner_state::freeing);
    CHECK(owner_word::from_bits(w.bits()).bits() == w.bits());
    const guard_word g = guard_word::pack(16777215, 1);
    CHECK(g.gen() == 16777215);
    CHECK(g.value() == 1);
    CHECK(guard_word::from_bits(g.bits()).bits() == g.bits());
    CHECK(next_gen(16777215) == 1);
    CHECK(next_gen(0) == 1);
    CHECK(next_gen(7) == 8);
}

TEST_CASE("a free abandoned after any step is finished by the next scan") {
    constexpr sharedbox::field_spec fields[1] = {{0, 8, sharedbox::kind_int}};
    for (int k = 0; k <= 3; ++k) {
        CAPTURE(k);
        const std::string name = unique("slots-abandoned");
        auto h = handle::create(name, fields, 8, 1, 4, {});
        REQUIRE(h.has_value());
        const auto slot = h->register_waiter();
        REQUIRE((slot && *slot == 0));
        std::thread waiting = wait_in_slot_0(*h);
        REQUIRE(h->sleepers() == 1);
        sharedbox::waiter_slot &s = slot_0(*h);
        const owner_word dead = owner_word::pack(no_process, word_of(s).gen(), owner_state::owned);
        atomic(s.owner).store(dead.bits());

        view first(*h);
        REQUIRE(sharedbox::detail::begin_free(record_of(s), dead));
        const owner_word freeing = owner_word::pack(no_process, dead.gen(), owner_state::freeing);
        if (k > 0)
            sharedbox::detail::finish_slot_free(first.table, 0, freeing,
                                                [k](int step) noexcept { return step != k; });
        view second(*h);
        sharedbox::detail::free_dead_waiters(second.table);

        CHECK(word_of(s).state() == owner_state::free);
        CHECK(word_of(s).gen() == dead.gen());
        CHECK(s.start == 0);
        CHECK(s.pidns == sharedbox::detail::current_pidns());
        CHECK(s.asleep_on == 0);
        CHECK(h->sleepers() == (k == 1 ? 1u : 0u));
        REQUIRE(h->interrupt(0).has_value());
        waiting.join();
        CHECK(h->sleepers() == (k == 1 ? 1u : 0u));
        h->release_waiter(0);
        static_cast<void>(sharedbox::unlink(name));
    }
}

TEST_CASE("a late freer changes nothing once the slot is claimed again") {
    constexpr sharedbox::field_spec fields[1] = {{0, 8, sharedbox::kind_int}};
    for (int stop = 1; stop <= 2; ++stop) {
        CAPTURE(stop);
        const std::string name = unique("slots-late");
        auto h = handle::create(name, fields, 8, 1, 4, {});
        REQUIRE(h.has_value());
        fake_dead_sleeper(*h, 0);
        sharedbox::waiter_slot &s = slot_0(*h);
        const owner_word dead = word_of(s);
        REQUIRE(sharedbox::detail::begin_free(record_of(s), dead));

        // The first freer stalls after step stop; meanwhile a second freer finishes the free, and this
        // process claims the slot and waits in it.
        std::thread waiting;
        std::uint64_t owner = 0, start = 0, pidns = 0;
        std::uint32_t asleep_on = 0;
        view first(*h);
        view second(*h);
        sharedbox::detail::finish_slot_free(
            first.table, 0, owner_word::pack(no_process, dead.gen(), owner_state::freeing), [&](int step) {
                if (step != stop)
                    return true;
                sharedbox::detail::free_dead_waiters(second.table);
                const auto slot = h->register_waiter();
                CHECK((slot && *slot == 0));
                waiting = wait_in_slot_0(*h);
                owner = s.owner;
                start = s.start;
                pidns = s.pidns;
                asleep_on = s.asleep_on;
                return true;
            });
        CHECK(word_of(s).state() == owner_state::owned);
        CHECK(word_of(s).gen() == dead.gen() + 1);
        CHECK(s.owner == owner);
        CHECK(s.start == start);
        CHECK(s.pidns == pidns);
        CHECK(s.asleep_on == asleep_on);
        CHECK(h->sleepers() == 1);
        REQUIRE(h->interrupt(0).has_value());
        waiting.join();
        CHECK(h->sleepers() == 0);
        CHECK(h->waiter_held(0));
        h->release_waiter(0);
        static_cast<void>(sharedbox::unlink(name));
    }
}

#ifndef _WIN32
TEST_CASE("a late freer leaves the namespace a new claimer stored before its start time") {
    constexpr sharedbox::field_spec fields[1] = {{0, 8, sharedbox::kind_int}};
    const std::string name = unique("slots-late-pidns");
    auto h = handle::create(name, fields, 8, 1, 4, {});
    REQUIRE(h.has_value());
    const std::uint64_t own = sharedbox::detail::current_pidns();
    REQUIRE(own != 0);
    // A dead claimer that stamped its namespace but not its start time, its free begun.
    sharedbox::waiter_slot &s = slot_0(*h);
    s.start = 0;
    s.pidns = own;
    const owner_word freeing = owner_word::pack(no_process, 1, owner_state::freeing);
    s.owner = freeing.bits();

    // The first freer stalls before its stamp step; meanwhile a second freer finishes the free and a
    // claimer stores its namespace and stalls before its start time.
    std::optional<owner_word> claiming;
    view first(*h);
    view second(*h);
    sharedbox::detail::finish_slot_free(first.table, 0, freeing, [&](int step) {
        if (step == 2) {
            sharedbox::detail::free_dead_waiters(second.table);
            claiming = sharedbox::detail::claim_free(record_of(s));
            atomic(s.pidns).store(own);
        }
        return true;
    });
    REQUIRE(claiming.has_value());
    // The rest of seal, after its namespace store.
    atomic(s.start).store(sharedbox::detail::current_start());
    std::uint64_t expected = claiming->bits();
    REQUIRE(atomic(s.owner).compare_exchange_strong(
        expected, owner_word::pack(claiming->pid(), claiming->gen(), owner_state::owned).bits()));
    CHECK(s.pidns == own);
    CHECK(sharedbox::detail::slot_is_mine(first.table, 0).has_value());
    static_cast<void>(sharedbox::unlink(name));
}
#endif

TEST_CASE("a free clears the start stamp and leaves pidns to the next claimer") {
    constexpr sharedbox::field_spec fields[1] = {{0, 8, sharedbox::kind_int}};
    const std::string name = unique("slots-free-stamps");
    auto h = handle::create(name, fields, 8, 1, 4, {});
    REQUIRE(h.has_value());
    sharedbox::waiter_slot &s = slot_0(*h);
    s.start = 12345;
    s.pidns = 777;
    s.owner = owner_word::pack(no_process, 1, owner_state::freeing).bits();

    view other(*h);
    sharedbox::detail::free_dead_waiters(other.table);
    CHECK(word_of(s).state() == owner_state::free);
    CHECK(s.start == 0);
    CHECK(s.pidns == 777);

    const auto slot = h->register_waiter();
    REQUIRE((slot && *slot == 0));
    CHECK(s.pidns == sharedbox::detail::current_pidns());
    CHECK(h->waiter_held(0));
    h->release_waiter(0);
    static_cast<void>(sharedbox::unlink(name));
}

TEST_CASE("a guard word of another generation is not taken back") {
    constexpr sharedbox::field_spec fields[1] = {{0, 8, sharedbox::kind_int}};
    const std::string name = unique("slots-guard-gen");
    auto h = handle::create(name, fields, 8, 1, 4, {});
    REQUIRE(h.has_value());
    const auto slot = h->register_waiter();
    REQUIRE((slot && *slot == 0));
    std::thread waiting = wait_in_slot_0(*h);
    sharedbox::waiter_slot &s = slot_0(*h);
    const std::uint32_t guard = atomic(s.asleep_on).load();
    view other(*h);
    CHECK(sharedbox::detail::take_back_sleeper(other.table, s, word_of(s).gen() - 1) == nullptr);
    CHECK(atomic(s.asleep_on).load() == guard);
    CHECK(h->sleepers() == 1);
    REQUIRE(h->interrupt(0).has_value());
    waiting.join();
    CHECK(h->sleepers() == 0);
    h->release_waiter(0);
    static_cast<void>(sharedbox::unlink(name));
}

TEST_CASE("a claimer freed between its claim and its seal claims again") {
    constexpr sharedbox::field_spec fields[1] = {{0, 8, sharedbox::kind_int}};
    const std::string name = unique("slots-seal");
    auto h = handle::create(name, fields, 8, 1, 4, {});
    REQUIRE(h.has_value());
    sharedbox::waiter_slot &s = slot_0(*h);
    const auto claiming = sharedbox::detail::claim_free(record_of(s));
    REQUIRE(claiming.has_value());
    CHECK(claiming->state() == owner_state::claiming);
    CHECK(claiming->pid() == sharedbox::detail::current_pid());
    CHECK(claimed(*h) == 1);

    REQUIRE(sharedbox::detail::begin_free(record_of(s), *claiming));
    view other(*h);
    sharedbox::detail::finish_slot_free(other.table, 0,
                                        owner_word::pack(claiming->pid(), claiming->gen(), owner_state::freeing));
    CHECK(!sharedbox::detail::seal(record_of(s), *claiming));
    CHECK(word_of(s).state() == owner_state::free);
    CHECK(claimed(*h) == 0);

    const auto slot = h->register_waiter();
    REQUIRE((slot && *slot == 0));
    CHECK(h->waiter_held(0));
    CHECK(word_of(s).gen() == claiming->gen() + 1);
    h->release_waiter(0);
    CHECK(claimed(*h) == 0);
    static_cast<void>(sharedbox::unlink(name));
}

TEST_CASE("a freer that read a word since replaced changes nothing") {
    constexpr sharedbox::field_spec fields[1] = {{0, 8, sharedbox::kind_int}};
    const std::string name = unique("slots-aba");
    auto h = handle::create(name, fields, 8, 1, 4, {});
    REQUIRE(h.has_value());
    const auto slot = h->register_waiter();
    REQUIRE((slot && *slot == 0));
    sharedbox::waiter_slot &s = slot_0(*h);
    const owner_word mine = word_of(s);

    // A word this process could have read before the slot changed hands: the same pid, an older generation.
    const owner_word stale = owner_word::pack(mine.pid(), mine.gen() - 1, owner_state::owned);
    CHECK(!sharedbox::detail::begin_free(record_of(s), stale));
    CHECK(s.owner == mine.bits());
    CHECK(h->waiter_held(0));
    h->release_waiter(0);
    static_cast<void>(sharedbox::unlink(name));
}

TEST_CASE("freeing the slot of an owner killed inside a wait takes it out of the sleepers count") {
    constexpr sharedbox::field_spec fields[1] = {{0, 8, sharedbox::kind_int}};
    const std::string name = unique("slots-sleeper");
    auto h = handle::create(name, fields, 8, 1, 4, {});
    REQUIRE(h.has_value());
    fake_dead_sleeper(*h, 0);
    REQUIRE(h->sleepers() == 1);

    const auto slot = h->register_waiter();
    REQUIRE(slot.has_value());
    CHECK(*slot == 0);
    CHECK(h->sleepers() == 0);
    CHECK(slot_0(*h).asleep_on == 0);
    CHECK(claimed(*h) == 1);
    h->release_waiter(*slot);
    static_cast<void>(sharedbox::unlink(name));
}

TEST_CASE("freeing a dead owner's slot that names no sleepers count changes no count") {
    constexpr sharedbox::field_spec fields[1] = {{0, 8, sharedbox::kind_int}};
    const std::string name = unique("slots-corrupt-sleeper");
    auto h = handle::create(name, fields, 8, 1, 4, {});
    REQUIRE(h.has_value());
    // A box has one sleeper count, at index 0.
    fake_dead_sleeper(*h, 1);

    const auto slot = h->register_waiter();
    REQUIRE(slot.has_value());
    CHECK(*slot == 0);
    CHECK(slot_0(*h).asleep_on == 0);
    CHECK(claimed(*h) == 1);
    CHECK(h->sleepers() == 1);
    h->release_waiter(*slot);
    atomic(sleepers(*h)).fetch_sub(1);
    static_cast<void>(sharedbox::unlink(name));
}

#ifndef _WIN32

TEST_CASE("a process killed while one of its threads waits leaves a slot whose freeing restores sleepers") {
    constexpr sharedbox::field_spec fields[1] = {{0, 8, sharedbox::kind_int}};
    const std::string name = unique("slots-killed-sleeper");
    auto h = handle::create(name, fields, 8, 1, 4, {});
    REQUIRE(h.has_value());
    const pid_t child = fork();
    REQUIRE(child >= 0);
    if (child == 0) {
        auto mine = handle::open(name, sharedbox::seconds(1.0));
        if (!mine)
            _exit(1);
        const auto slot = mine->register_waiter();
        if (!slot)
            _exit(2);
        std::thread([&] {
            static_cast<void>(mine->wait(*slot, mine->generation(), sharedbox::seconds(10.0)));
        }).detach();
        const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (atomic(slot_0(*mine).asleep_on).load() == 0)
            if (std::chrono::steady_clock::now() > limit)
                _exit(3);
            else
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
        // Leaves without destructors, as a killed process would, while the other thread still waits.
        _exit(0);
    }
    int code = 0;
    REQUIRE(waitpid(child, &code, 0) == child);
    REQUIRE((WIFEXITED(code) && WEXITSTATUS(code) == 0));
    CHECK(h->sleepers() == 1);

    const auto slot = h->register_waiter();
    REQUIRE(slot.has_value());
    CHECK(h->sleepers() == 0);
    CHECK(claimed(*h) == 1);
    h->release_waiter(*slot);
    static_cast<void>(sharedbox::unlink(name));
}

TEST_CASE("a child that inherited a parent's slot cannot wait in it") {
    constexpr sharedbox::field_spec fields[1] = {{0, 8, sharedbox::kind_int}};
    const std::string name = unique("slots-forked-wait");
    auto h = handle::create(name, fields, 8, 1, 4, {});
    REQUIRE(h.has_value());
    const auto slot = h->register_waiter();
    REQUIRE(slot.has_value());
    const pid_t child = fork();
    REQUIRE(child >= 0);
    if (child == 0) {
        const auto waited = h->wait(*slot, h->generation(), sharedbox::seconds(0.1));
        _exit(!waited && waited.error().code == sharedbox::status::range ? 0 : 1);
    }
    int code = 0;
    REQUIRE(waitpid(child, &code, 0) == child);
    CHECK((WIFEXITED(code) && WEXITSTATUS(code) == 0));
    CHECK(h->sleepers() == 0);
    h->release_waiter(*slot);
    static_cast<void>(sharedbox::unlink(name));
}

TEST_CASE("a dead owner's slot is freed only when both namespaces are known and equal") {
    constexpr sharedbox::field_spec fields[1] = {{0, 8, sharedbox::kind_int}};
    const std::uint64_t own = sharedbox::detail::current_pidns();
    const std::string name = unique("slots");
    CHECK(own != 0);
    auto h = handle::create(name, fields, 8, 1, 4, {});
    REQUIRE(h.has_value());

    fake_dead_owner(*h, own);
    CHECK(registering_frees_slot_0(*h));

    fake_dead_owner(*h, own + 1);
    CHECK(!registering_frees_slot_0(*h));

    fake_dead_owner(*h, 0);
    CHECK(!registering_frees_slot_0(*h));

    // This process's own namespace unknown, as without /proc: the cache holds the namespace plus one.
    sharedbox::detail::cache().pidns.store(1);
    CHECK(sharedbox::detail::current_pidns() == 0);
    fake_dead_owner(*h, 0);
    CHECK(!registering_frees_slot_0(*h));
    fake_dead_owner(*h, own);
    CHECK(!registering_frees_slot_0(*h));
    sharedbox::detail::cache().pidns.store(0);

    CHECK(claimed(*h) == 0);
    static_cast<void>(sharedbox::unlink(name));
}
#endif

TEST_CASE("a time namespace other than the initial one changes the namespace value") {
    using sharedbox::detail::initial_time_namespace;
    using sharedbox::detail::namespace_value;
    constexpr std::uint64_t pid_ns = 0xEFFFFFFCu;
    CHECK(namespace_value(pid_ns, 0) == pid_ns);
    CHECK(namespace_value(pid_ns, initial_time_namespace) == pid_ns);
    CHECK(namespace_value(pid_ns, 0xF0000123u) == (pid_ns | std::uint64_t{0xF0000123u} << 32));
    CHECK(namespace_value(pid_ns, 0xF0000123u) != namespace_value(pid_ns, 0xF0000124u));
    CHECK(namespace_value(0, 0xF0000123u) == 0);
}

TEST_CASE("a handle from a capsule frees its waiter slot before it releases the capsule") {
    constexpr sharedbox::field_spec fields[1] = {{0, 8, sharedbox::kind_int}};
    const std::string name = unique("slots-capsule");
    auto made = handle::create(name, fields, 8, 1, 4, {});
    REQUIRE(made.has_value());
    auto watcher = handle::open(name, sharedbox::seconds(1.0));
    REQUIRE(watcher.has_value());
    sbx_handle *capsule = std::move(*made).to_capsule();
    REQUIRE(capsule != nullptr);
    {
        auto taken = handle::from_capsule(capsule);
        REQUIRE(taken.has_value());
        REQUIRE(taken->register_waiter().has_value());
        CHECK(claimed(*watcher) == 1);
    }
    // Freed in a mapping already released, the slot would crash the test or stay counted.
    CHECK(claimed(*watcher) == 0);
    delete capsule;
    static_cast<void>(sharedbox::unlink(name));
}
