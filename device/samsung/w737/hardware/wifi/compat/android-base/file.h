// SPDX-License-Identifier: Apache-2.0
// Minimal libbase subset for building wpa_supplicant against the public NDK.
#pragma once

#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include <string>

namespace android::base {

inline bool ReadFileToString(const std::string& path, std::string* content) {
    content->clear();
    const int fd = TEMP_FAILURE_RETRY(open(path.c_str(), O_RDONLY | O_CLOEXEC));
    if (fd < 0) return false;
    char buf[4096];
    ssize_t n;
    while ((n = TEMP_FAILURE_RETRY(read(fd, buf, sizeof(buf)))) > 0) {
        content->append(buf, static_cast<size_t>(n));
    }
    const int saved_errno = errno;
    close(fd);
    errno = saved_errno;
    return n == 0;
}

inline bool WriteStringToFile(const std::string& content, const std::string& path, mode_t mode,
                              uid_t owner, gid_t group) {
    const int fd = TEMP_FAILURE_RETRY(
            open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW, mode));
    if (fd < 0) return false;
    bool ok = true;
    size_t off = 0;
    while (ok && off < content.size()) {
        const ssize_t n = TEMP_FAILURE_RETRY(write(fd, content.data() + off, content.size() - off));
        if (n <= 0) {
            ok = false;
        } else {
            off += static_cast<size_t>(n);
        }
    }
    // fchmod is needed because umask may have cleared bits of `mode`.
    ok = ok && fchmod(fd, mode) == 0 && fchown(fd, owner, group) == 0;
    const int saved_errno = errno;
    close(fd);
    if (!ok) unlink(path.c_str());
    errno = saved_errno;
    return ok;
}

inline bool RemoveFileIfExists(const std::string& path, std::string* error = nullptr) {
    if (unlink(path.c_str()) == 0 || errno == ENOENT) return true;
    if (error != nullptr) *error = strerror(errno);
    return false;
}

}  // namespace android::base
