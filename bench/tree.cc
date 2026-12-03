// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "bench/tree.h"

#include <fcntl.h>
#include <sys/types.h>

#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/status.h"

namespace dcfs_bench {
namespace {

// The layout tree.h draws: two decimal digits per path component (chosen: 100
// entries per directory, and 100 directories under each top-level one).
constexpr uint64_t kEntriesPerDir = 100;
constexpr uint64_t kDirsPerTop = 100;
// chosen: longer than any path these functions print ("t/999/99/f99" is 12
// bytes); snprintf truncates anything longer.
constexpr size_t kPathBufBytes = 64;
// The modes of a new directory and file under the usual umask 022 (umask(2):
// 0777 & ~022 = 0755 and 0666 & ~022 = 0644).
constexpr mode_t kDirMode = 0755;
constexpr mode_t kFileMode = 0644;

}  // namespace

std::string EntryPath(uint64_t i) {
  char buf[kPathBufBytes];
  snprintf(buf, sizeof buf, "t/%03u/%02u/f%02u",
           static_cast<unsigned>(i / (kEntriesPerDir * kDirsPerTop)),
           static_cast<unsigned>((i / kEntriesPerDir) % kDirsPerTop),
           static_cast<unsigned>(i % kEntriesPerDir));
  return buf;
}

std::string BigPath(uint64_t j) {
  char buf[kPathBufBytes];
  snprintf(buf, sizeof buf, "big/f%06u", static_cast<unsigned>(j));
  return buf;
}

namespace {

bool MkdirP(const dcfs::FileDescriptor &rootfd, const std::string &rel) {
  std::string cur;
  size_t pos = 0;
  while (pos <= rel.size()) {
    size_t next = rel.find('/', pos);
    if (next == std::string::npos) next = rel.size();
    cur = rel.substr(0, next);
    if (!cur.empty()) {
      absl::Status made = dcfs::backing::Mkdirat(rootfd, cur, kDirMode);
      if (!made.ok() && dcfs::StatusToErrno(made) != EEXIST) {
        fprintf(stderr, "mkdir %s: %s\n", cur.c_str(), made.ToString().c_str());
        return false;
      }
    }
    pos = next + 1;
  }
  return true;
}

bool WriteFile(const dcfs::FileDescriptor &rootfd, const std::string &rel) {
  absl::StatusOr<dcfs::FileDescriptor> fd = dcfs::backing::Openat(
      rootfd, rel, O_WRONLY | O_CREAT | O_TRUNC, kFileMode);
  if (!fd.ok()) {
    fprintf(stderr, "create %s: %s\n", rel.c_str(),
            fd.status().ToString().c_str());
    return false;
  }
  char data[kFileBytes];
  memset(data, 'x', sizeof data);
  absl::StatusOr<size_t> n = dcfs::backing::Write(*fd, data, sizeof data);
  const bool ok = n.ok() && *n == sizeof data;
  if (!ok) {
    fprintf(stderr, "write %s: wrote %zu of %zu bytes: %s\n", rel.c_str(),
            n.ok() ? *n : size_t{0}, sizeof data,
            n.status().ToString().c_str());
  }
  return ok;
}

}  // namespace

bool MakeTree(const std::string &root, uint64_t entries, uint64_t big) {
  absl::StatusOr<dcfs::FileDescriptor> root_fd =
      dcfs::backing::Openat(dcfs::DirFd::Cwd(), root, O_RDONLY | O_DIRECTORY);
  if (!root_fd.ok()) {
    fprintf(stderr, "open %s: %s\n", root.c_str(),
            root_fd.status().ToString().c_str());
    return false;
  }
  const dcfs::FileDescriptor &rootfd = *root_fd;
  bool ok = MkdirP(rootfd, "t") && MkdirP(rootfd, "big") &&
            MkdirP(rootfd, "deep/l1/l2/l3/l4/l5/l6") &&
            WriteFile(rootfd, DeepPath());
  std::string last_dir;
  for (uint64_t i = 0; ok && i < entries; ++i) {
    std::string p = EntryPath(i);
    std::string dir = p.substr(0, p.rfind('/'));
    if (dir != last_dir) {
      ok = MkdirP(rootfd, dir);
      last_dir = dir;
    }
    ok = ok && WriteFile(rootfd, p);
  }
  for (uint64_t j = 0; ok && j < big; ++j) ok = WriteFile(rootfd, BigPath(j));
  return ok;
}

}  // namespace dcfs_bench
