#pragma once

#include <filesystem>
#include <string>

namespace vellum {

struct LocalFileValidation {
    bool ok = false;
    std::string reason;
    uint64_t size_bytes = 0;
};

LocalFileValidation validate_local_media_file(const std::filesystem::path& path);

}  // namespace vellum
