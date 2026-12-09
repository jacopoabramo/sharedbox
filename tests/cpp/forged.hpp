// Forged owners of the records in a segment, for the tests in this folder.
#pragma once

#include <sharedbox/sharedbox.hpp>

#include <cstdint>

// Above INT_MAX on Linux and not a multiple of 4 on Windows: no process has this pid.
inline constexpr std::uint32_t no_process = 0xFFFFFFF1u;

// The start time a forged owner records.
inline constexpr std::uint64_t forged_start = 12345;

// The owner word stored at owner, such as a waiter slot's, a reader entry's or the sender's.
inline sharedbox::detail::owner_word word_of(const std::uint64_t &owner) {
    return sharedbox::detail::owner_word::from_bits(sharedbox::detail::atomic(owner).load());
}

// Makes s look owned by an exited process killed inside a wait that added 1 to sleepers, the sleeper count
// at index in the slot table, and stored its guard word in asleep_on.
inline void fake_dead_sleeper(sharedbox::waiter_slot &s, std::uint32_t &sleepers, std::uint8_t index) {
    using sharedbox::detail::atomic;
    s.start = forged_start;
    s.pidns = sharedbox::detail::current_pidns();
    s.owner = sharedbox::detail::owner_word::pack(no_process, 1, sharedbox::detail::owner_state::owned).bits();
    atomic(sleepers).fetch_add(1);
    s.asleep_on = sharedbox::detail::guard_word::pack(1, index).bits();
}
