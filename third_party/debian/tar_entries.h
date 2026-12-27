// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The entries of a tar file.
#ifndef DCFS_THIRD_PARTY_DEBIAN_TAR_ENTRIES_H_
#define DCFS_THIRD_PARTY_DEBIAN_TAR_ENTRIES_H_

#include <sys/types.h>

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"

namespace dcfs {

enum class TarKind { kFile, kDirectory, kSymlink, kHardLink };

struct TarEntry {
  std::string name;
  TarKind kind = TarKind::kFile;
  // The permission bits, those of set-id and the sticky one included.
  mode_t mode = 0;
  uid_t uid = 0;
  gid_t gid = 0;
  int64_t mtime = 0;
  // The contents of a file; they point into the text the entry was read from.
  std::string_view contents;
  // What a link names.
  std::string target;
};

// The entries of the POSIX ustar text `tar`, in their order. Any other type of
// entry, those of the longer formats (pax, GNU) included, is an error: a file
// is never left out without a word.
absl::StatusOr<std::vector<TarEntry>> ReadTar(std::string_view tar);

// The entries as such a text. A name or a target longer than the header's field
// is an error.
absl::StatusOr<std::string> WriteTar(std::span<const TarEntry> entries);

}  // namespace dcfs

#endif  // DCFS_THIRD_PARTY_DEBIAN_TAR_ENTRIES_H_
