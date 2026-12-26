// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The index of the published Tips of the Week of the pinned abseil.github.io.
#ifndef DCFS_THIRD_PARTY_ABSEIL_TIPS_TIPS_INDEX_H_
#define DCFS_THIRD_PARTY_ABSEIL_TIPS_TIPS_INDEX_H_

#include <string>
#include <vector>

#include "absl/status/statusor.h"

namespace dcfs {

// A file of the archive: `<date>-totw-<number>.md`, without its directory.
struct TipPost {
  std::string name;
  std::string text;
};

struct TipsIndex {
  // A line for each tip: its number, title and file, separated by tabs.
  std::string index;
  // The tips themselves, each under a heading `# TotW #N: title`.
  std::string text;
};

// The tips among `posts`, in the order of their numbers. A post is a tip only
// if its front matter says `published: true`; of a tip published twice (the
// 2018 and 2022 files of number 3) the later file counts.
absl::StatusOr<TipsIndex> IndexTips(std::vector<TipPost> posts);

}  // namespace dcfs

#endif  // DCFS_THIRD_PARTY_ABSEIL_TIPS_TIPS_INDEX_H_
