#pragma once

#include <memory>

struct IDWriteFontCollection;

namespace kirakara::show::win32 {

// One private collection for the lifetime of a host, including its Cast worker.
using FontCollection = std::shared_ptr<IDWriteFontCollection>;
[[nodiscard]] FontCollection load_font_directory(const wchar_t* directory);

} // namespace kirakara::show::win32
