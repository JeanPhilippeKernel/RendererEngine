#pragma once
#include <cstdint>
#include <filesystem>

namespace ZEngine::Cook::Tests
{
    // The caller excludes editor/import writers and supplies an empty directory
    // outside the project. Startup-only cooks once for the prototype exporter.
    int RunProjectSmoke(const std::filesystem::path& project, const std::filesystem::path& workspace, uint64_t maximum_working_bytes, uint32_t expected_entities = UINT32_MAX, bool enable_lua_content = false, bool startup_only = false);
} // namespace ZEngine::Cook::Tests
