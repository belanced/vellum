#pragma once

#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <string>

#include "vellum/protocol.h"

namespace vellum {

struct Config {
    std::string decoder = "auto";
    uint32_t software_threads = 2;
    uint32_t fps_cap = 60;
    VellumScalingMode scaling = VELLUM_SCALE_COVER;
    std::string loop_mode = "keyframe";
    uint32_t fallback_threshold = VELLUM_DEFAULT_FALLBACK_THRESHOLD;
    uint32_t fence_timeout_ms = VELLUM_DEFAULT_FENCE_TIMEOUT_MS;

    std::string default_media;
    std::map<std::string, std::string> output_media;
    std::string panoramic_media;
};

std::filesystem::path default_config_path();
std::optional<Config> load_config(const std::filesystem::path& path, std::string& error_out);

}  // namespace vellum
