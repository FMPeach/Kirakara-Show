#pragma once

#include <windows.h>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cwchar>
#include <mutex>

// Best effort only. Each line is a complete record; a reader discards a torn
// final line. No URLs, source names, exception text or per-frame logging.
namespace cast_diag {
#ifdef KIRAKARA_TEST_CAST_FAILURES
inline bool inject(const char* at) noexcept {
    char mode[48]{};
    return GetEnvironmentVariableA("KIRAKARA_CAST_TEST_FAILURE", mode, sizeof mode)
        && lstrcmpA(mode, at) == 0;
}
#endif
constexpr UINT transport_failed = WM_APP + 128;
struct Journal {
    std::atomic<std::uint64_t> operation{};
    std::atomic<unsigned> serial{};
    HWND window{};
    SRWLOCK lock = SRWLOCK_INIT;
    std::uint64_t file_id{};
    unsigned records{};

    void append(const char* part, const char* step, const char* result,
                const char* detail) noexcept {
        const auto id = operation.load();
        if (!id) return;
        const auto saved = GetLastError();
        AcquireSRWLockExclusive(&lock);
        if (file_id != id) { file_id = id; records = 0; }
        wchar_t dir[1024]{}, path[1152]{};
        const auto size = GetEnvironmentVariableW(L"LOCALAPPDATA", dir, 1024);
        if (size && size < 1024 && records < 192) {
            std::swprintf(path, 1152, L"%ls\\Kirakara\\CastDiagnostics\\%016llX.show",
                dir, static_cast<unsigned long long>(id));
            const auto file = CreateFileW(path, FILE_APPEND_DATA,
                FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (file != INVALID_HANDLE_VALUE) {
                char line[384];
                const int length = std::snprintf(line, sizeof line, "%s|%s|%s|%s\n",
                    part, step, result, detail);
                DWORD written{};
                if (length > 0 && length < static_cast<int>(sizeof line)) {
                    WriteFile(file, line, length, &written, nullptr);
                    ++records;
                }
                CloseHandle(file);
            }
        }
        ReleaseSRWLockExclusive(&lock);
        SetLastError(saved);
    }
};

inline thread_local Journal* current{};
struct Scope {
    Journal* previous = current;
    explicit Scope(Journal* value) noexcept { current = value; }
    ~Scope() { current = previous; }
};
inline void event(const char* part, const char* step,
                  const char* status = "enter", const char* detail = "") noexcept {
    if (current) current->append(part, step, status, detail);
}
inline void code(const char* part, const char* step, unsigned long value,
                 const char* kind = "hr") noexcept {
    char text[16];
    std::snprintf(text, sizeof text, "0x%08lX", value);
    event(part, step, kind, text);
}
inline void result(const char* part, const char* step, HRESULT hr) noexcept {
    if (FAILED(hr)) code(part, step, hr);
    else event(part, step, "ok");
}
inline void name(const char* part, const char* field, const wchar_t* value) noexcept {
    char text[96]{};
    unsigned i = 0;
    for (; value[i] && i < sizeof text - 1; ++i) {
        const auto c = value[i];
        if (c < 32 || c > 126 || c == '|' || c == '\\' || c == '/' || c == ':') return;
        text[i] = static_cast<char>(c);
    }
    if (i) event(part, field, "info", text);
}
// Post to the owning window; never join an encoder from its own thread.
// A failure posted by a rejected profile cannot tear down its replacement.
inline void notifyFailure() noexcept {
    if (current && current->window)
        PostMessageW(current->window, transport_failed, current->serial.load(), 0);
}
// Startup failure can fall back; a running encoder must hand stop to the host.
template<class Encoder, class Run>
void encoderThread(Journal* journal, Encoder& encoder, const char* part, Run run) noexcept {
    Scope scope(journal);
    try {
#ifdef KIRAKARA_TEST_CAST_FAILURES
        if (inject(part)) throw 1;
#endif
        run();
    }
    catch (...) { event(part, "thread", "exception"); }
    bool lost{};
    {
        std::lock_guard lock(encoder.mutex);
        lost = encoder.startup_succeeded && !encoder.stop_requested;
        if (!encoder.startup_complete) {
            encoder.startup_complete = true;
            encoder.startup_succeeded = false;
        }
        encoder.running = false;
    }
    encoder.startup_ready.notify_all();
    encoder.state_changed.notify_all();
    if (lost) notifyFailure();
}
} // namespace cast_diag
