// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "bench/tree.h"

#include <fcntl.h>
#include <sys/types.h>

#include <array>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <string>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_format.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"

namespace dcfs {
namespace {

// The layout tree.h draws: two decimal digits per path component (chosen: 100
// entries per directory, and 100 directories under each top-level one).
constexpr uint64_t kEntriesPerDir = 100;
constexpr uint64_t kDirsPerTop = 100;
// The modes of a new directory and file under the usual umask 022 (umask(2):
// 0777 & ~022 = 0755 and 0666 & ~022 = 0644).
constexpr mode_t kDirMode = 0755;
constexpr mode_t kFileMode = 0644;

}  // namespace

std::string BenchEntryPath(uint64_t i) {
  return absl::StrFormat(
      "t/%03u/%02u/f%02u", i / (kEntriesPerDir * kDirsPerTop),
      (i / kEntriesPerDir) % kDirsPerTop, i % kEntriesPerDir);
}

std::string BenchBigPath(uint64_t j) { return absl::StrFormat("big/f%06u", j); }

namespace {

bool MkdirP(const FileDescriptor &rootfd, const std::string &rel) {
  std::string cur;
  size_t pos = 0;
  while (pos <= rel.size()) {
    size_t next = rel.find('/', pos);
    if (next == std::string::npos) next = rel.size();
    cur = rel.substr(0, next);
    if (!cur.empty()) {
      absl::Status made = BackingMkdirat(rootfd, cur, kDirMode);
      if (!made.ok() && StatusToErrno(made) != EEXIST) {
        absl::FPrintF(stderr, "mkdir %s: %s\n", cur, made.ToString());
        return false;
      }
    }
    pos = next + 1;
  }
  return true;
}

bool WriteFile(const FileDescriptor &rootfd, const std::string &rel) {
  absl::StatusOr<FileDescriptor> fd =
      BackingOpenat(rootfd, rel, O_WRONLY | O_CREAT | O_TRUNC, kFileMode);
  if (!fd.ok()) {
    absl::FPrintF(stderr, "create %s: %s\n", rel, fd.status().ToString());
    return false;
  }
  std::array<char, kBenchFileBytes> data{};
  data.fill('x');
  absl::StatusOr<size_t> n = BackingWrite(*fd, data.data(), data.size());
  const bool ok = n.ok() && *n == data.size();
  if (!ok) {
    absl::FPrintF(stderr, "write %s: wrote %zu of %zu bytes: %s\n", rel,
                  n.ok() ? *n : size_t{0}, data.size(), n.status().ToString());
  }
  return ok;
}

}  // namespace

bool MakeBenchTree(const std::string &root, uint64_t entries, uint64_t big) {
  absl::StatusOr<FileDescriptor> root_fd =
      BackingOpenat(DirFd::kCwd, root, O_RDONLY | O_DIRECTORY);
  if (!root_fd.ok()) {
    absl::FPrintF(stderr, "open %s: %s\n", root, root_fd.status().ToString());
    return false;
  }
  const FileDescriptor &rootfd = *root_fd;
  bool ok = MkdirP(rootfd, "t") && MkdirP(rootfd, "big") &&
            MkdirP(rootfd, "deep/l1/l2/l3/l4/l5/l6") &&
            WriteFile(rootfd, BenchDeepPath());
  std::string last_dir;
  for (uint64_t i = 0; ok && i < entries; ++i) {
    std::string p = BenchEntryPath(i);
    std::string dir = p.substr(0, p.rfind('/'));
    if (dir != last_dir) {
      ok = MkdirP(rootfd, dir);
      last_dir = dir;
    }
    ok = ok && WriteFile(rootfd, p);
  }
  for (uint64_t j = 0; ok && j < big; ++j) {
    ok = WriteFile(rootfd, BenchBigPath(j));
  }
  return ok;
}

}  // namespace dcfs
