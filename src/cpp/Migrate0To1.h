#pragma once
#include <filesystem>

inline bool Migrate0To1(const std::filesystem::path& /*path*/) {
    return true;
}
