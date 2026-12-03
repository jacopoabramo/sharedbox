// Producer: a C++ thread that reads its rate and count from a Settings box and sends Sample items into a
// stream, both taken from Python objects with sharedbox/python.hpp. The thread never calls into Python.
#include <nanobind/nanobind.h>
#include <sharedbox/python.hpp>
#include <sharedbox/sharedbox.hpp>

#include "capsule_consumer_types.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>

namespace nb = nanobind;
using namespace nb::literals;
namespace types = capsule_consumer_types;

namespace {

// The longest wait between two samples; the thread reads the box again after it.
constexpr double max_period_s = 3600.0;

std::string status_text(sharedbox::status code) {
    static constexpr std::array<const char *, 19> names{
        "ok",          "exists",        "not_found",     "layout",     "schema",
        "corrupt",     "lock_timeout",  "timeout",       "no_slot",    "range",
        "os",          "kind_mismatch", "foreign",       "busy",       "ended",
        "interrupted", "released",      "metadata_full", "unsupported"};
    const int index = -static_cast<int>(code);
    if (index >= 0 && index < static_cast<int>(names.size()))
        return names[static_cast<std::size_t>(index)];
    return "status " + std::to_string(static_cast<int>(code));
}

sharedbox::handle take_settings(nb::handle obj) {
    std::optional<sharedbox::handle> box = sharedbox::python::take_box(obj.ptr(), SETTINGS_SCHEMA_HASH);
    if (!box)
        throw nb::python_error();
    if (!types::check<types::settings>(*box))
        throw nb::type_error("Settings is laid out differently than this extension reads it");
    return std::move(*box);
}

sharedbox::stream take_samples(nb::handle obj) {
    std::optional<sharedbox::stream> stream = sharedbox::python::take_stream(obj.ptr(), SAMPLE_SCHEMA_HASH);
    if (!stream)
        throw nb::python_error();
    if (!types::check<types::sample>(*stream))
        throw nb::type_error("Sample is laid out differently than this extension writes it");
    return std::move(*stream);
}

sharedbox::stream_sender claim_sender(sharedbox::stream &stream) {
    sharedbox::result<sharedbox::stream_sender> sender = stream.sender();
    if (!sender)
        throw std::runtime_error("cannot send on the stream: " + status_text(sender.error().code));
    return std::move(*sender);
}

class Producer {
public:
    Producer(nb::handle settings, nb::handle stream)
        : box_(take_settings(settings)), stream_(take_samples(stream)), sender_(claim_sender(stream_)) {
        // A read waits up to 5 s for another process's write lock; stop() ends that wait through cancel_.
        box_.set_wait_cancel(&cancel_);
    }

    Producer(const Producer &) = delete;
    Producer &operator=(const Producer &) = delete;

    ~Producer() {
        // Only the thread runs without Python, so the join needs no release of the GIL.
        if (std::thread thread = halt(); thread.joinable())
            thread.join();
    }

    void start() {
        std::lock_guard lock(mutex_);
        if (thread_.joinable() || stopping_ || closed_)
            throw std::runtime_error(stopping_ || closed_ ? "the producer has stopped"
                                                          : "the producer is already running");
        thread_ = std::thread([this] { run(); });
    }

    void stop() {
        std::thread thread = halt();
        if (thread.joinable()) {
            nb::gil_scoped_release release;
            thread.join();
        }
        std::string error;
        {
            std::lock_guard lock(mutex_);
            error = std::exchange(error_, {});
        }
        if (!error.empty())
            throw std::runtime_error(error);
    }

private:
    // Asks the thread to stop, ends a send it waits in, and hands over the thread for the caller to join.
    std::thread halt() {
        std::thread thread;
        {
            std::lock_guard lock(mutex_);
            stopping_ = true;
            cancel_.store(true);
            // interrupt must not overlap close, which the thread calls under the same lock.
            if (!closed_)
                static_cast<void>(sender_.interrupt());
            thread = std::move(thread_);
        }
        wake_.notify_all();
        return thread;
    }

    void run() {
        send_until_done();
        std::lock_guard lock(mutex_);
        sender_.close();
        closed_ = true;
    }

    void send_until_done() {
        for (std::int64_t i = 0;; ++i) {
            const std::optional<types::settings> current = read_settings();
            if (!current)
                return;
            const double rate_hz = current->rate_hz;
            const std::int64_t count = current->count;
            if (!(rate_hz > 0) || !std::isfinite(rate_hz))
                return fail("rate_hz must be positive and finite, got " + std::to_string(rate_hz));
            if (count < 0)
                return fail("count must be 0 or more, got " + std::to_string(count));
            if (count > 0 && i >= count)
                return;
            const types::sample item{i, static_cast<double>(i) * 0.5};
            const auto sent = sender_.send(std::as_bytes(std::span{&item, 1}), sharedbox::seconds(1.0));
            std::unique_lock lock(mutex_);
            if (!sent) {
                if (!(sent.error().code == sharedbox::status::interrupted && stopping_))
                    fail_locked("send failed: " + status_text(sent.error().code));
                return;
            }
            // Capped, because a period past the clock's range overflows in wait_for and does not wait at all.
            const std::chrono::duration<double> period(std::min(1.0 / rate_hz, max_period_s));
            if (wake_.wait_for(lock, period, [this] { return stopping_; }))
                return;
        }
    }

    std::optional<types::settings> read_settings() {
        const auto got = types::read<types::settings>(box_);
        if (!got) {
            std::lock_guard lock(mutex_);
            // A wait that stop() cancelled is not an error.
            if (!stopping_)
                fail_locked("reading Settings failed: " + status_text(got.error().code));
            return std::nullopt;
        }
        return *got;
    }

    void fail(std::string message) {
        std::lock_guard lock(mutex_);
        fail_locked(std::move(message));
    }

    void fail_locked(std::string message) {
        if (error_.empty())
            error_ = std::move(message);
    }

    // Declared before box_, which watches it until the handle is destroyed.
    std::atomic<bool> cancel_{false};
    sharedbox::handle box_;
    // Declared before sender_, which uses its state and so is destroyed first.
    sharedbox::stream stream_;
    sharedbox::stream_sender sender_;
    // Guards everything below, and the sender's interrupt and close.
    std::mutex mutex_;
    std::condition_variable wake_;
    std::thread thread_;
    bool stopping_ = false;
    bool closed_ = false;
    std::string error_;
};

} // namespace

NB_MODULE(_producer, m) {
    nb::class_<Producer>(m, "Producer",
                         "Send Sample items into a stream from a C++ thread, at the rate a Settings box sets.\n\n"
                         "Raises TypeError for a box that is not a Settings or a stream of another item "
                         "type, and RuntimeError when another sender holds the stream.")
        .def(nb::init<nb::handle, nb::handle>(), "settings"_a, "stream"_a)
        .def("start", &Producer::start, "Start the thread; RuntimeError if it runs or has stopped.")
        .def("stop", &Producer::stop,
             "Stop the thread and wait for it; RuntimeError with the error that ended it, if any.")
        .def(
            "__enter__",
            [](Producer &producer) -> Producer & {
                producer.start();
                return producer;
            },
            nb::rv_policy::reference)
        .def(
            "__exit__", [](Producer &producer, nb::handle, nb::handle, nb::handle) { producer.stop(); },
            nb::arg().none(), nb::arg().none(), nb::arg().none());
}
