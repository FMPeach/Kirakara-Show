#pragma once

#include <algorithm>
#include <filesystem>
#include <string>
#include <vector>

namespace kirakara::show::detail {

// Only the directory supplied by the host is searched, never a KRL-relative path.
inline std::vector<std::filesystem::path> font_files(const std::filesystem::path& directory) {
    namespace fs = std::filesystem;
    std::vector<fs::path> files;
    if (!directory.is_absolute()) return files;
    std::error_code ec;
    for (fs::directory_iterator it(directory, ec), end; !ec && it != end; it.increment(ec)) {
        if (!fs::is_regular_file(it->symlink_status(ec))) continue;
        auto ext = it->path().extension().native();
        for (auto& c : ext) if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
        if (ext == fs::path(".ttf").native() || ext == fs::path(".otf").native())
            files.push_back(it->path());
    }
    std::sort(files.begin(), files.end());
    return files;
}

inline bool kosugi_maru_alias(const std::wstring& lower_name) {
    return lower_name == L"motoyalmaru w3 mono" || lower_name == L"motoyalmaru";
}

} // namespace kirakara::show::detail
