// SPDX-License-Identifier: Apache-2.0
// Minimal android-base runtime shim for /vendor/lib64/libbase.so (required by drm_hwcomposer HWC3)

#include <android-base/file.h>
#include <android-base/strings.h>

#include <cerrno>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace android::base {

bool ReadFileToString(const std::string& path, std::string* content, bool follow_symlinks) {
    if (!content) {
        errno = EINVAL;
        return false;
    }
    content->clear();
    int flags = O_RDONLY | O_CLOEXEC;
    if (!follow_symlinks) {
        flags |= O_NOFOLLOW;
    }
    const int fd = ::open(path.c_str(), flags);
    if (fd < 0) {
        return false;
    }
    struct stat st {};
    if (::fstat(fd, &st) == 0 && st.st_size > 0) {
        content->reserve(static_cast<size_t>(st.st_size));
    }
    char buf[4096];
    for (;;) {
        const ssize_t n = ::read(fd, buf, sizeof(buf));
        if (n > 0) {
            content->append(buf, static_cast<size_t>(n));
        } else if (n == 0) {
            break;
        } else if (errno == EINTR) {
            continue;
        } else {
            const int saved = errno;
            ::close(fd);
            errno = saved;
            return false;
        }
    }
    ::close(fd);
    return true;
}

bool WriteStringToFile(const std::string& content, const std::string& path, bool follow_symlinks) {
    int flags = O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC;
    if (!follow_symlinks) {
        flags |= O_NOFOLLOW;
    }
    const int fd = ::open(path.c_str(), flags, 0666);
    if (fd < 0) {
        return false;
    }
    const char* p = content.data();
    size_t rem = content.size();
    while (rem > 0) {
        const ssize_t n = ::write(fd, p, rem);
        if (n > 0) {
            p += n;
            rem -= static_cast<size_t>(n);
        } else if (n < 0 && errno == EINTR) {
            continue;
        } else {
            const int saved = errno;
            ::close(fd);
            errno = saved;
            return false;
        }
    }
    ::close(fd);
    return true;
}

std::vector<std::string> Tokenize(const std::string& s, const std::string& delimiters) {
    std::vector<std::string> out;
    size_t pos = 0;
    while (pos < s.size()) {
        const size_t start = s.find_first_not_of(delimiters, pos);
        if (start == std::string::npos) {
            break;
        }
        const size_t end = s.find_first_of(delimiters, start);
        if (end == std::string::npos) {
            out.emplace_back(s.substr(start));
            break;
        }
        out.emplace_back(s.substr(start, end - start));
        pos = end + 1;
    }
    return out;
}

}  // namespace android::base
