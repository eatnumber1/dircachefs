// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest/names_corpus.h"

#include <algorithm>
#include <cstddef>
#include <initializer_list>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "bedrock/status.h"
#include "bedrock/subprocess.h"

namespace dcfs {
namespace {

constexpr std::string_view kTestutil = "/test/data/testutil";
// chosen: enough to see what kind of difference it is.
constexpr size_t kLinesShown = 20;

}  // namespace

absl::StatusOr<std::string> NamesCommand(
    std::string_view command,
    std::initializer_list<std::string_view> arguments) {
  std::vector<std::string> argv = {"testutil", absl::StrCat("names-", command)};
  argv.insert(argv.end(), arguments.begin(), arguments.end());
  ASSIGN_OR_RETURN(ProgramRun run,
                   RunProgram(kTestutil, argv, Capture::kOutput));
  if (run.wait_status == 0) return std::move(run.output);
  return InternalErrorBuilder() << absl::StrJoin(argv, " ") << ": wait status "
                                << run.wait_status << "\n"
                                << run.output;
}

std::string DifferingLines(std::string_view a, std::string_view b) {
  if (a == b) return "";
  std::vector<std::string_view> lines_a = absl::StrSplit(a, '\n');
  std::vector<std::string_view> lines_b = absl::StrSplit(b, '\n');
  auto [at_a, at_b] = std::ranges::mismatch(lines_a, lines_b);
  std::string shown;
  for (size_t i = 0; i < kLinesShown && at_a != lines_a.end(); ++i) {
    absl::StrAppend(&shown, "< ", *at_a++, "\n");
  }
  for (size_t i = 0; i < kLinesShown && at_b != lines_b.end(); ++i) {
    absl::StrAppend(&shown, "> ", *at_b++, "\n");
  }
  return shown;
}

absl::Status CompareNames(std::string_view a, std::string_view b) {
  ASSIGN_OR_RETURN(std::string dump_a, NamesCommand("dump", {a}));
  ASSIGN_OR_RETURN(std::string dump_b, NamesCommand("dump", {b}));
  if (dump_a == dump_b) return absl::OkStatus();
  return InternalErrorBuilder()
         << "the dump of " << a << " differs from that of " << b << ":\n"
         << DifferingLines(dump_a, dump_b);
}

}  // namespace dcfs
