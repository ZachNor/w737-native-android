// SPDX-License-Identifier: Apache-2.0
// Minimal libbase subset for building hostapd against the public NDK.
#pragma once

#include <unistd.h>

namespace android::base {

class unique_fd {
  public:
    explicit unique_fd(int fd) : fd_(fd) {}
    ~unique_fd() {
        if (fd_ >= 0) close(fd_);
    }
    unique_fd(const unique_fd&) = delete;
    unique_fd& operator=(const unique_fd&) = delete;

    int get() const { return fd_; }

  private:
    int fd_;
};

}  // namespace android::base
