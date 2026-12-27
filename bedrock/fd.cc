// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "bedrock/fd.h"

#include <string>
#include <utility>

#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/strings/str_format.h"
#include "bedrock/fd_raw.h"
#include "bedrock/syscalls.h"

namespace bedrock {

FileDescriptor::FileDescriptor() = default;

FileDescriptor::FileDescriptor(FdKey, int fd) : fd_(fd) {}

FileDescriptor::~FileDescriptor() {
  if (fd_ == -1) return;
  // Note that a failure to close is not recoverable. We must leak the fd.
  if (absl::Status st = syscalls::close(std::move(*this)); !st.ok()) {
    LOG(ERROR) << st;
  }
}

int FileDescriptor::operator*(FdKey) const { return fd_; }

int FileDescriptor::Release(FdKey) && {
  int fd = fd_;
  fd_ = -1;
  return fd;
}

void FileDescriptor::Leak() && { fd_ = -1; }

bool FileDescriptor::valid() const { return fd_ != -1; }

absl::Status FileDescriptor::Close() {
  if (fd_ == -1) {
    return absl::OkStatus();  // Already closed
  }
  // Move the fd to a temporary to avoid using fd_ after close
  FileDescriptor tmp(std::move(*this));
  return syscalls::close(std::move(tmp));
}

FileDescriptor::FileDescriptor(FileDescriptor &&o) noexcept : FileDescriptor() {
  *this = std::move(o);
}

FileDescriptor &FileDescriptor::operator=(FileDescriptor &&o) noexcept {
  // The old descriptor closes now, not when `o` dies: `o` is often an lvalue
  // that outlives the assignment. A self-move leaves it as it was.
  if (this == &o) return *this;
  FileDescriptor old;
  std::swap(old.fd_, fd_);
  std::swap(fd_, o.fd_);
  return *this;
}

BorrowedFd::BorrowedFd(int fd) : fd_(FdAccess::Wrap(fd)) {}

BorrowedFd::~BorrowedFd() { std::move(fd_).Leak(); }

std::string ProcFdPath(const FileDescriptor &fd) {
  return absl::StrFormat("/proc/self/fd/%d", FdAccess::Get(fd));
}

std::string ProcFdInfoPath(const FileDescriptor &fd) {
  return absl::StrFormat("/proc/self/fdinfo/%d", FdAccess::Get(fd));
}

}  // namespace bedrock
