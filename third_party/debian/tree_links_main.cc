// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// tree_links TREE REPORT: normalises the unpacked tree (tree_links.h) and
// writes what it changed to REPORT. The step of debian_tree after `tar`.
#include <cstddef>
#include <cstdio>
#include <fstream>
#include <span>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_format.h"
#include "dcfs/span_of.h"
#include "third_party/debian/tree_links.h"

namespace {

// The program, the tree and the report: the command line's words.
constexpr size_t kArguments = 3;
// What a command line used wrongly exits with (the shells' convention).
constexpr int kUsage = 2;

}  // namespace

int main(int argc, char **argv) {
  std::span<char *> args = dcfs::SpanOf(argv, static_cast<size_t>(argc));
  if (args.size() != kArguments) {
    absl::FPrintF(stderr, "usage: tree_links TREE REPORT\n");
    return kUsage;
  }
  absl::StatusOr<dcfs::TreeReport> report = dcfs::NormaliseTree(args[1]);
  if (!report.ok()) {
    static_cast<void>(std::fprintf(stderr, "tree_links: %s\n",
                                   report.status().ToString().c_str()));
    return 1;
  }
  std::ofstream(args[2]) << dcfs::FormatReport(*report);
  return 0;
}
