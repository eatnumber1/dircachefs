// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest/pjdfstest.h"

#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/container/btree_set.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "bedrock/status.h"
#include "bedrock/testonly/files.h"
#include "re2/re2.h"
#include "test/qemu/spawn.h"

namespace dcfs {
namespace {

std::vector<std::string_view> DataLines(std::string_view text) {
  std::vector<std::string_view> lines =
      absl::StrSplit(text, '\n', absl::SkipWhitespace());
  std::erase_if(
      lines, [](std::string_view line) { return absl::StartsWith(line, "#"); });
  return lines;
}

// "<shard> <value>" of each line.
std::vector<std::pair<std::string_view, std::string_view>> Pairs(
    std::string_view text) {
  std::vector<std::pair<std::string_view, std::string_view>> pairs;
  for (std::string_view line : DataLines(text)) {
    pairs.push_back(absl::StrSplit(line, absl::MaxSplits(' ', 1)));
  }
  return pairs;
}

// Every "<dir>/<file>.t" below `tests`, sorted.
absl::StatusOr<std::vector<std::string>> TestFiles(const std::string &tests) {
  ASSIGN_OR_RETURN(std::vector<std::string> paths, ListTree(tests));
  std::vector<std::string> files;
  for (std::string_view path : paths) {
    path.remove_prefix(tests.size() + 1);
    if (absl::EndsWith(path, ".t")) files.emplace_back(path);
  }
  absl::c_sort(files);
  return files;
}

// Adds what one test file printed (TAP: "ok <n>", "not ok <n>", the text
// after either being free) to `run`.
void AddResults(std::string_view file, std::string_view output,
                PjdfstestRun &run) {
  for (std::string_view line : absl::StrSplit(output, '\n')) {
    bool failed = absl::ConsumePrefix(&line, "not ");
    if (!absl::ConsumePrefix(&line, "ok ")) continue;
    std::string_view number =
        line.substr(0, line.find_first_not_of("0123456789"));
    if (number.empty()) continue;
    ++run.checks;
    if (failed) run.failures.insert(absl::StrCat(file, ":", number));
  }
}

}  // namespace

absl::StatusOr<std::vector<std::string>> PjdfstestShard(
    const std::string &tests, std::string_view table, std::string_view shard) {
  std::vector<std::pair<std::string_view, std::string_view>> rows =
      Pairs(table);
  ASSIGN_OR_RETURN(std::vector<std::string> files, TestFiles(tests));
  std::erase_if(files, [&](std::string_view file) {
    auto row = absl::c_find_if(rows, [&](const auto &candidate) {
      std::string_view rest = file;
      return RE2::Consume(&rest, candidate.second);
    });
    return row == rows.end() || row->first != shard;
  });
  if (files.empty()) {
    return NotFoundErrorBuilder()
           << "shard '" << shard << "' has no test file in " << tests;
  }
  return files;
}

absl::StatusOr<size_t> PjdfstestChecks(std::string_view counts,
                                       std::string_view shard) {
  for (auto [name, number] : Pairs(counts)) {
    size_t checks = 0;
    if (name == shard && absl::SimpleAtoi(number, &checks)) return checks;
  }
  return NotFoundErrorBuilder()
         << "no number of checks for shard '" << shard << "'";
}

absl::btree_set<std::string> PjdfstestListed(
    std::string_view list, std::span<const std::string> files) {
  absl::btree_set<std::string> listed;
  for (std::string_view line : DataLines(list)) {
    std::string_view file = line.substr(0, line.rfind(':'));
    if (absl::c_linear_search(files, file)) listed.emplace(line);
  }
  return listed;
}

absl::StatusOr<PjdfstestRun> RunPjdfstest(std::span<const std::string> shell,
                                          const std::string &tests,
                                          std::span<const std::string> files,
                                          const std::string &directory) {
  PjdfstestRun run;
  for (const std::string &file : files) {
    std::vector<std::string> argv(shell.begin(), shell.end());
    argv.push_back(absl::StrCat(tests, "/", file));
    // The exit status says nothing: a file whose checks fail exits with 0.
    ASSIGN_OR_RETURN(
        SpawnResult result,
        Spawn(argv.front(), argv,
              {.capture = SpawnCapture::kStdout, .directory = directory}));
    AddResults(file, result.output, run);
  }
  return run;
}

absl::Status InstallPjdfstest(const PjdfstestSuite &suite) {
  RETURN_IF_ERROR(MakeDirectory("/etc"));
  RETURN_IF_ERROR(
      WriteStringToFile("/etc/passwd",
                        "root:x:0:0:root:/:/bin/sh\n"
                        "nobody:x:65534:65534:nobody:/:/bin/false\n"));
  RETURN_IF_ERROR(
      WriteStringToFile("/etc/group", "root:x:0:\nnobody:x:65534:\n"));
  std::vector<std::string> unzip_argv = {"unzip", "-q",
                                         suite.data + "/pjdfstest_tests", "-d",
                                         suite.data + "/stripped_pjdfstest"};
  ASSIGN_OR_RETURN(SpawnResult unzip, Spawn("/bin/busybox", unzip_argv));
  if (unzip.wait_status == 0) return absl::OkStatus();
  return InternalErrorBuilder() << "unzip: " << unzip.output;
}

absl::StatusOr<PjdfstestFailures> RunPjdfstestShard(
    const PjdfstestSuite &suite, std::string_view shard, std::string_view list,
    const std::string &directory) {
  std::string tests = absl::StrCat(suite.data, "/stripped_pjdfstest/tests");
  ASSIGN_OR_RETURN(
      std::string table,
      ReadFileToString(absl::StrCat(suite.data, "/guest/pjdfstest.shards")));
  ASSIGN_OR_RETURN(
      std::string counts,
      ReadFileToString(absl::StrCat(suite.data, "/guest/pjdfstest.checks")));
  ASSIGN_OR_RETURN(std::vector<std::string> files,
                   PjdfstestShard(tests, table, shard));
  ASSIGN_OR_RETURN(size_t checks, PjdfstestChecks(counts, shard));
  ASSIGN_OR_RETURN(PjdfstestRun run,
                   RunPjdfstest(suite.shell, tests, files, directory));
  if (run.checks != checks) {
    return FailedPreconditionErrorBuilder()
           << "shard " << shard << " ran " << run.checks << " checks, not "
           << checks << "; failing: " << absl::StrJoin(run.failures, " ");
  }
  return PjdfstestFailures{.seen = std::move(run.failures),
                           .listed = PjdfstestListed(list, files)};
}

}  // namespace dcfs
