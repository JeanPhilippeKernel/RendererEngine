#pragma once
#include <filesystem>
#include <string>
#include <string_view>

namespace ZEngine::Helpers
{
    // Construct a native filesystem path from UTF-8, including on Windows.
    [[nodiscard]] inline std::filesystem::path PathFromUTF8(std::string_view path)
    {
        return std::filesystem::path(std::u8string(path.begin(), path.end()));
    }
} // namespace ZEngine::Helpers
