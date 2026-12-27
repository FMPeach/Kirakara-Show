#include "../apps/show_host/cast/cast_journal.h"

#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <thread>

namespace {
struct Encoder {
    std::mutex mutex;
    std::condition_variable startup_ready, state_changed;
    bool startup_complete{}, startup_succeeded{}, stop_requested{}, running{};
};

// Exercise the real entry point without creating a GPU or an MFT. Startup
// failure must wake its caller. Only loss of a running stream posts a stop.
bool check(cast_diag::Journal& journal, bool started, bool stopping) {
    Encoder encoder;
    const auto serial = ++journal.serial;
    std::unique_lock lock(encoder.mutex);
    std::thread worker([&] {
        cast_diag::encoderThread(&journal, encoder, "h264", [&] {
            if (started) {
                std::lock_guard guard(encoder.mutex);
                encoder.startup_complete = encoder.startup_succeeded = true;
                encoder.running = true;
                encoder.stop_requested = stopping;
                encoder.startup_ready.notify_one();
            }
            throw 1;
        });
    });
    const bool ready = encoder.startup_ready.wait_for(lock,
        std::chrono::seconds(3), [&] { return encoder.startup_complete; });
    lock.unlock();
    worker.join();

    MSG message{};
    const auto failure = cast_diag::transport_failed;
    const bool posted = PeekMessageW(&message, journal.window, failure, failure, PM_REMOVE);
    const bool ok = ready && encoder.startup_succeeded == started && !encoder.running
        && posted == (started && !stopping) && (!posted || message.wParam == serial);
    if (!ok) std::fprintf(stderr, "started=%d stopping=%d ready=%d posted=%d\n",
        int(started), int(stopping), int(ready), int(posted));
    return ok;
}
} // namespace

int main() {
    cast_diag::Journal journal;
    journal.window = CreateWindowExW(0, L"STATIC", nullptr, 0, 0, 0, 0, 0,
        HWND_MESSAGE, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!journal.window) return 1;
    const bool ok = check(journal, false, false) && check(journal, true, false)
        && check(journal, true, true);
    DestroyWindow(journal.window);
    return ok ? 0 : 2;
}
