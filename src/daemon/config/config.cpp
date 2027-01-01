#include "daemon/config/config.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <fstream>
#include <sstream>

namespace vellum {

namespace {

std::string trim(std::string s) {
    auto not_space = [](unsigned char ch) { return !std::isspace(ch); };
    s.erase(s.begin(), std::find_if(s.begin(), s.end(), not_space));
    s.erase(std::find_if(s.rbegin(), s.rend(), not_space).base(), s.end());
    return s;
}

std::string strip_comment(const std::string& line) {
    bool in_quotes = false;
    for (size_t i = 0; i < line.size(); ++i) {
        if (line[i] == '"' && (i == 0 || line[i - 1] != '\\')) {
            in_quotes = !in_quotes;
        } else if (line[i] == '#' && !in_quotes) {
            return line.substr(0, i);
        }
    }
    return line;
}

std::string unquote(std::string s) {
    s = trim(std::move(s));
    if (s.size() >= 2 && s.front() == '"' && s.back() == '"') {
        return s.substr(1, s.size() - 2);
    }
    return s;
}

VellumScalingMode parse_scaling(const std::string& value) {
    if (value == "contain") return VELLUM_SCALE_CONTAIN;
    if (value == "stretch") return VELLUM_SCALE_STRETCH;
    if (value == "panoramic") return VELLUM_SCALE_PANORAMIC;
    return VELLUM_SCALE_COVER;
}

std::string resolve_media_path(const std::string& raw) {
    if (raw.empty()) return raw;
    if (raw.rfind("~/", 0) == 0) {
        if (const char* home = std::getenv("HOME"); home && *home) {
            return (std::filesystem::path(home) / raw.substr(2)).string();
        }
    }
    std::filesystem::path p(raw);
    if (p.is_absolute()) {
        return raw;
    }
    if (const char* xdg_data = std::getenv("XDG_DATA_HOME"); xdg_data && *xdg_data) {
        return (std::filesystem::path(xdg_data) / "vellum" / "wallpapers" / p).string();
    }
    if (const char* home = std::getenv("HOME"); home && *home) {
        return (std::filesystem::path(home) / ".local" / "share" / "vellum" / "wallpapers" / p).string();
    }
    return raw;
}

}  // namespace

std::filesystem::path default_config_path() {
    if (const char* xdg = std::getenv("XDG_CONFIG_HOME"); xdg && *xdg) {
        return std::filesystem::path(xdg) / "vellum" / "config.toml";
    }
    if (const char* home = std::getenv("HOME"); home && *home) {
        return std::filesystem::path(home) / ".config" / "vellum" / "config.toml";
    }
    return std::filesystem::path("config.toml");
}

std::optional<Config> load_config(const std::filesystem::path& path, std::string& error_out) {
    std::ifstream in(path);
    if (!in.is_open()) {
        error_out = "Unable to open config file: " + path.string();
        return std::nullopt;
    }

    Config cfg;
    std::string section;
    std::string raw_line;
    size_t line_no = 0;

    while (std::getline(in, raw_line)) {
        ++line_no;
        std::string line = trim(strip_comment(raw_line));
        if (line.empty()) continue;

        if (line.front() == '[' && line.back() == ']') {
            section = trim(line.substr(1, line.size() - 2));
            continue;
        }

        const auto eq = line.find('=');
        if (eq == std::string::npos) {
            error_out = "Malformed line " + std::to_string(line_no) + " in " + path.string();
            return std::nullopt;
        }

        std::string key = trim(line.substr(0, eq));
        std::string val = unquote(line.substr(eq + 1));

        try {
            if (section == "general" || section.empty()) {
                if (key == "media") cfg.default_media = resolve_media_path(val);
                else if (key == "decoder") cfg.decoder = val;
                else if (key == "software_threads") cfg.software_threads = static_cast<uint32_t>(std::stoul(val));
                else if (key == "fps_cap") cfg.fps_cap = static_cast<uint32_t>(std::stoul(val));
                else if (key == "scaling") cfg.scaling = parse_scaling(val);
                else if (key == "loop_mode") cfg.loop_mode = val;
                else if (key == "fallback_threshold") cfg.fallback_threshold = static_cast<uint32_t>(std::stoul(val));
                else if (key == "fence_timeout_ms") cfg.fence_timeout_ms = static_cast<uint32_t>(std::stoul(val));
            } else if (section == "panoramic") {
                if (key == "media") cfg.panoramic_media = resolve_media_path(val);
            } else if (section.rfind("outputs.", 0) == 0) {
                std::string connector = unquote(section.substr(8));
                if (key == "media" && !connector.empty()) {
                    cfg.output_media[connector] = resolve_media_path(val);
                }
            }
        } catch (const std::exception& ex) {
            error_out = "Invalid value at line " + std::to_string(line_no) + ": " + ex.what();
            return std::nullopt;
        }
    }

    if (cfg.software_threads == 0) cfg.software_threads = 1;
    if (cfg.fallback_threshold == 0) cfg.fallback_threshold = VELLUM_DEFAULT_FALLBACK_THRESHOLD;
    return cfg;
}

}  // namespace vellum
