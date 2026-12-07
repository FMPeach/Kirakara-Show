#pragma once

#include <cstdint>
#include <memory>

namespace kirakara::show::win32 {
struct PixelRect;

// Producer-thread D2D drawing snapshot. Keeps cached drawing commands, not a
// full-canvas bitmap. Consumers must share the recording's D2D resource domain.
class RecordedDrawing {
public:
    RecordedDrawing();
    ~RecordedDrawing();
    RecordedDrawing(const RecordedDrawing&) = delete;
    RecordedDrawing& operator=(const RecordedDrawing&) = delete;

    // Renderers recording to a command list must use the original canvas size;
    // a command list itself has no finite GetSize().
    [[nodiscard]] bool begin(void* d2d_context);
    [[nodiscard]] bool finish();
    void cancel() noexcept;
    void reset() noexcept;
    [[nodiscard]] bool draw(void* d2d_context, const PixelRect* clip = nullptr) const;
    [[nodiscard]] bool intersects(float x, float y, float width, float height) const noexcept;
    [[nodiscard]] std::uint64_t revision() const noexcept;
    [[nodiscard]] bool valid() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace kirakara::show::win32
