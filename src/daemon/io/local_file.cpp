#include "daemon/io/local_file.hpp"

#include <fcntl.h>
#include <sys/stat.h>
#include <sys/vfs.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>

namespace vellum {

namespace {

constexpr unsigned long kFuseSuperMagic = 0x65735546UL;
constexpr unsigned long kNfsSuperMagic = 0x6969UL;
constexpr unsigned long kCifsSuperMagic = 0xFF534D42UL;
constexpr unsigned long kSmb2SuperMagic = 0xFE534D42UL;

bool is_disallowed_network_fs(unsigned long fs_magic) {
    return fs_magic == kFuseSuperMagic || fs_magic == kNfsSuperMagic ||
           fs_magic == kCifsSuperMagic || fs_magic == kSmb2SuperMagic;
}

}  // namespace

LocalFileValidation validate_local_media_file(const std::filesystem::path& path) {
    LocalFileValidation result;

    struct stat st {};
    if (::stat(path.c_str(), &st) != 0) {
        result.reason = std::string("stat failed: ") + std::strerror(errno);
        return result;
    }
    if (!S_ISREG(st.st_mode)) {
        result.reason = "path is not a regular file";
        return result;
    }
    if (::access(path.c_str(), R_OK) != 0) {
        result.reason = std::string("file not readable: ") + std::strerror(errno);
        return result;
    }

    struct statfs sfs {};
    if (::statfs(path.c_str(), &sfs) == 0 && is_disallowed_network_fs(static_cast<unsigned long>(sfs.f_type))) {
        result.reason = "network/FUSE filesystem rejected by local-only policy";
        return result;
    }

    result.ok = true;
    result.size_bytes = static_cast<uint64_t>(st.st_size);
    return result;
}

}  // namespace vellum
