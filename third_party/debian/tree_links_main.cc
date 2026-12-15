// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// tree_links TREE REPORT: normalises the unpacked tree (tree_links.h) and
// writes what it changed to REPORT. The step of debian_tree after `tar`.
#include <cstdio>
#include <fstream>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "third_party/debian/tree_links.h"

namespace {

// The program, the tree and the report: the command line's words.
constexpr int kArguments = 3;
// What a command line used wrongly exits with (the shells' convention).
constexpr int kUsage = 2;

}  // namespace

int main(int argc, char **argv) {
  if (argc != kArguments) {
    static_cast<void>(std::fputs("usage: tree_links TREE REPORT\n", stderr));
    return kUsage;
  }
  absl::StatusOr<dcfs::debian::TreeReport> report =
      dcfs::debian::NormaliseTree(argv[1]);
  if (!report.ok()) {
    static_cast<void>(std::fprintf(stderr, "tree_links: %s\n",
                                   report.status().ToString().c_str()));
    return 1;
  }
  std::ofstream(argv[2]) << dcfs::debian::FormatReport(*report);
  return 0;
}
