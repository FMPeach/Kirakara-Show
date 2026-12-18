#pragma once

#include <memory>
#include <string>

namespace kirakara::show::skia {

class FontDirectory;
using FontCollection = std::shared_ptr<const FontDirectory>;
[[nodiscard]] FontCollection load_font_directory(const std::string& directory);

} // namespace kirakara::show::skia
