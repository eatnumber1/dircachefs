// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest/stress_checks.h"

#include <fcntl.h>
#include <sys/stat.h>

#include <algorithm>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/no_destructor.h"
#include "absl/base/nullability.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/crc/crc32c.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/escape.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/subprocess.h"
#include "bedrock/testonly/files.h"
#include "re2/re2.h"

namespace dcfs {
namespace {

// chosen: the files of a run are up to some MiB, most of it holes.
constexpr size_t kChunk = size_t{1} << 20;
// chosen: enough to see what kind of difference it is.
constexpr size_t kLinesShown = 20;
// A tree of the root alone has its times and what names-dump says of it.
constexpr size_t kFewestLines = 3;

absl::StatusOr<absl::crc32c_t> Checksum(const std::string &path) {
  ASSIGN_OR_RETURN(FileDescriptor fd,
                   BackingOpenat(DirFd::kCwd, path, O_RDONLY | O_NOFOLLOW));
  std::string chunk(kChunk, '\0');
  absl::crc32c_t sum{0};
  while (true) {
    ASSIGN_OR_RETURN(size_t got, BackingRead(fd, chunk.data(), chunk.size()));
    if (got == 0) return sum;
    sum = absl::ExtendCrc32c(sum, std::string_view(chunk).substr(0, got));
  }
}

std::string LogEnd(std::string_view log) {
  std::vector<std::string_view> lines = absl::StrSplit(log, '\n');
  size_t shown = std::min(lines.size(), kLinesShown);
  return absl::StrJoin(std::span(lines).last(shown), "\n");
}

// What a line of the log says of an operation's end; op is empty for a line
// that says nothing of one.
struct Logged {
  std::string_view op;
  int err = 0;
};

// The lines are "<pid>/<opno>: <op> <arguments> <errno>". creat has the errno
// of its attribute call after its own; some have "error <errno>"; copyrange and
// splice have no number when they succeed; aread, awrite and io_uring's have
// "(res=<result>)", minus the errno if negative, before a last number that is
// not the operation's. Those of no operation: "<op> - no filename", "<op> - ...
// zero size", "... add id=" and "... source entry:".
Logged ReadLine(std::string_view line) {
  static const absl::NoDestructor<RE2> kOperation(R"(^\d+/\d+:\s+([^\s(]+))");
  static const absl::NoDestructor<RE2> kNoOperation(
      R"( - |id=[0-9-]+,parent=|entry: id=)");
  static const absl::NoDestructor<RE2> kResult(R"(res=(-?\d+))");
  static const absl::NoDestructor<RE2> kError(R"( error (\d+)$)");
  static const absl::NoDestructor<RE2> kCreat(R"(\s(-?\d+)\s+\S+\s*$)");
  static const absl::NoDestructor<RE2> kLast(R"(\s(-?\d+)\s*$)");
  Logged logged;
  if (!RE2::PartialMatch(line, *kOperation, &logged.op) ||
      RE2::PartialMatch(line, *kNoOperation)) {
    return {};
  }
  int64_t result = 0;
  if (RE2::PartialMatch(line, *kResult, &result)) {
    logged.err = result < 0 ? static_cast<int>(-result) : 0;
    return logged;
  }
  // (Each leaves err alone if it does not match.)
  if (RE2::PartialMatch(line, *kError, &logged.err)) return logged;
  if (logged.op == "creat" && RE2::PartialMatch(line, *kCreat, &logged.err)) {
    return logged;
  }
  RE2::PartialMatch(line, *kLast, &logged.err);
  return logged;
}

}  // namespace

absl::StatusOr<std::vector<std::string>> TreeDigest(std::string_view testutil,
                                                    std::string_view root) {
  ASSIGN_OR_RETURN(ProgramRun dump, RunProgram(testutil,
                                               std::vector<std::string>{
                                                   "testutil", "names-dump",
                                                   std::string(root), "meta"},
                                               Capture::kOutput));
  if (dump.wait_status != 0) {
    return InternalErrorBuilder() << "names-dump " << root << ": wait status "
                                  << dump.wait_status << "\n"
                                  << LogEnd(dump.output);
  }
  std::vector<std::string> lines =
      absl::StrSplit(dump.output, '\n', absl::SkipEmpty());
  ASSIGN_OR_RETURN(std::vector<std::string> paths, ListTree(root));
  paths.insert(paths.begin(), std::string(root));
  for (const std::string &path : paths) {
    ASSIGN_OR_RETURN(struct stat st,
                     BackingFstatat(DirFd::kCwd, path, AT_SYMLINK_NOFOLLOW));
    std::string line =
        absl::StrCat(".", EscapeBytes(absl::StripPrefix(path, root)),
                     " mtime=", st.st_mtim.tv_sec, ".", st.st_mtim.tv_nsec,
                     " ctime=", st.st_ctim.tv_sec, ".", st.st_ctim.tv_nsec);
    if (S_ISREG(st.st_mode)) {
      ASSIGN_OR_RETURN(absl::crc32c_t sum, Checksum(path));
      absl::StrAppend(&line, " crc32c=", sum);
    }
    lines.push_back(std::move(line));
  }
  return lines;
}

absl::Status SameTree(std::span<const std::string> served,
                      std::span<const std::string> backing) {
  if (served.size() < kFewestLines) {
    return FailedPreconditionErrorBuilder()
           << "the tree is empty: the run made nothing to compare";
  }
  // As sets, so that one name more does not put every later line out of step.
  absl::btree_set<std::string_view> a(served.begin(), served.end());
  absl::btree_set<std::string_view> b(backing.begin(), backing.end());
  // By line, which begins with the path: the two of one object are together.
  std::vector<std::pair<std::string_view, std::string_view>> differ;
  for (std::string_view line : a) {
    if (!b.contains(line)) differ.emplace_back(line, "served:  ");
  }
  for (std::string_view line : b) {
    if (!a.contains(line)) differ.emplace_back(line, "backing: ");
  }
  if (differ.empty() && absl::c_equal(served, backing)) return absl::OkStatus();
  absl::c_sort(differ);
  size_t shown = std::min(differ.size(), kLinesShown);
  return FailedPreconditionErrorBuilder()
         << differ.size() << " lines differ; the first:\n"
         << absl::StrJoin(std::span(differ).first(shown), "\n",
                          [](std::string *absl_nonnull out, const auto &line) {
                            absl::StrAppend(out, line.second, line.first);
                          });
}

absl::Status SameContents(std::string_view a, std::string_view b) {
  ASSIGN_OR_RETURN(std::string of_a, ReadFileToString(a));
  ASSIGN_OR_RETURN(std::string of_b, ReadFileToString(b));
  if (of_a == of_b) return absl::OkStatus();
  return FailedPreconditionErrorBuilder() << a << " differs from " << b;
}

absl::Status FsxCompleted(std::string_view output, int64_t operations) {
  std::string wanted =
      absl::StrCat("All ", operations, " operations completed A-OK!");
  std::vector<std::string_view> lines = absl::StrSplit(output, '\n');
  if (absl::c_linear_search(lines, wanted)) return absl::OkStatus();
  return FailedPreconditionErrorBuilder()
         << "fsx did not say '" << wanted << "'; its output ends:\n"
         << LogEnd(output);
}

std::vector<std::string> FsxDisabled(std::string_view output) {
  static const absl::NoDestructor<RE2> kDisabled(R"(^.*: (.*), disabling!$)");
  absl::btree_set<std::string> features;
  for (std::string_view line : absl::StrSplit(output, '\n')) {
    std::string feature;
    if (RE2::FullMatch(line, *kDisabled, &feature)) {
      features.insert(std::move(feature));
    }
  }
  return {features.begin(), features.end()};
}

FsstressResults ReadFsstressLog(std::string_view log) {
  FsstressResults results;
  for (std::string_view line : absl::StrSplit(log, '\n')) {
    Logged logged = ReadLine(line);
    if (logged.op.empty()) continue;
    ++results[{std::string(logged.op), logged.err}];
  }
  return results;
}

absl::Status FsstressWorked(const FsstressResults &results, int64_t least) {
  absl::btree_map<std::string_view, int64_t> successes;
  int64_t io_errors = 0;
  for (const auto &[ended, count] : results) {
    std::string_view op = ended.first;
    if (absl::StartsWith(op, "uring_")) op = "uring";
    if (ended.second == 0) successes[op] += count;
    if (ended.second == EIO) io_errors += count;
  }
  std::vector<std::string> wrong;
  auto want = [&](std::string_view op, int64_t at_least) {
    if (successes[op] < at_least) {
      wrong.push_back(absl::StrCat(op, " succeeded ", successes[op],
                                   " times, want ", at_least));
    }
  };
  for (std::string_view op :
       {"creat", "mkdir", "link", "symlink", "rename", "unlink", "write"}) {
    want(op, least);
  }
  for (std::string_view op : {"aread", "awrite", "uring"}) want(op, 1);
  if (io_errors > 0) {
    wrong.push_back(absl::StrCat(io_errors, " operations failed with EIO"));
  }
  if (wrong.empty()) return absl::OkStatus();
  return FailedPreconditionErrorBuilder() << absl::StrJoin(wrong, "; ");
}

}  // namespace dcfs
