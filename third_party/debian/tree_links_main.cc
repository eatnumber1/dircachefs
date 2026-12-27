// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// tree_links TREE REPORT [--exclude=PATH]... TAR...: unpacks each TAR into TREE
// but for the paths named, normalises the tree (tree_links.h) and writes what
// that changed to REPORT. The action of debian_tree.
#include <cstddef>
#include <cstdio>
#include <fstream>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_format.h"
#include "absl/strings/strip.h"
#include "bedrock/span_of.h"
#include "third_party/debian/tree_links.h"
#include "third_party/debian/unpack_tree.h"

namespace {

// The program, the tree and the report: the command line's first words.
constexpr size_t kFixedArguments = 3;
// What a command line used wrongly exits with (the shells' convention).
constexpr int kUsage = 2;

}  // namespace

int main(int argc, char **argv) {
  std::span<char *> args = dcfs::SpanOf(argv, static_cast<size_t>(argc));
  if (args.size() <= kFixedArguments) {
    absl::FPrintF(stderr,
                  "usage: tree_links TREE REPORT [--exclude=PATH]... TAR...\n");
    return kUsage;
  }
  std::vector<std::string> tars;
  std::vector<std::string> excludes;
  for (std::string_view argument : args.subspan(kFixedArguments)) {
    bool is_exclude = absl::ConsumePrefix(&argument, "--exclude=");
    (is_exclude ? excludes : tars).emplace_back(argument);
  }
  absl::Status unpacked = dcfs::UnpackTree(args[1], tars, excludes);
  absl::StatusOr<dcfs::TreeReport> report =
      unpacked.ok() ? dcfs::NormaliseTree(args[1]) : unpacked;
  if (!report.ok()) {
    absl::FPrintF(stderr, "tree_links: %v\n", report.status());
    return 1;
  }
  std::ofstream(args[2]) << dcfs::FormatReport(*report);
  return 0;
}
