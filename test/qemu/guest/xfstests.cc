// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest/xfstests.h"

#include <sys/mount.h>  // IWYU pragma: keep (MNT_DETACH)

#include <algorithm>
#include <cerrno>
#include <cstddef>
#include <cstdio>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "absl/types/span.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/status.h"
#include "bedrock/subprocess.h"
#include "bedrock/testonly/files.h"
#include "test/qemu/guest/xfstests_lists.h"

namespace dcfs {
namespace {

// Where the suite is in its image.
constexpr std::string_view kSuite = "/xfstests";

// The tests that the last `<label> ID ID...` of `output` names. The label need
// not begin its line: an interrupted `check` has printed the name of the test
// there, with no newline yet.
std::vector<std::string_view> Named(std::string_view output,
                                    std::string_view label) {
  std::vector<std::string_view> named;
  for (std::string_view line : absl::StrSplit(output, '\n')) {
    size_t at = line.find(label);
    if (at != std::string_view::npos) {
      named = absl::StrSplit(line.substr(at + label.size()), ' ',
                             absl::SkipEmpty());
    }
  }
  return named;
}

// The tests that ran to their end. `check` names a test among those that ran
// when it starts it, so the last one of an interrupted run may not have ended.
std::vector<std::string_view> Finished(std::string_view output) {
  std::vector<std::string_view> ran = Named(output, "Ran:");
  bool interrupted = absl::c_linear_search(
      std::vector<std::string_view>(absl::StrSplit(output, '\n')),
      "Interrupted!");
  if (interrupted && !ran.empty()) ran.pop_back();
  return ran;
}

// Unmounts what is mounted at the scratch directory: an interrupted `check`
// leaves the file system there.
absl::Status DetachScratch(const XfstestsSuite &suite) {
  if (suite.scratch.empty()) return absl::OkStatus();
  absl::Status detached = BackingUmount2(suite.scratch, MNT_DETACH);
  while (detached.ok()) {
    detached = BackingUmount2(suite.scratch, MNT_DETACH);
  }
  // umount(2): "EINVAL target is not a mount point."
  return StatusToErrno(detached) == EINVAL ? absl::OkStatus() : detached;
}

// The last lines of `text`.
std::string Tail(std::string_view text) {
  // chosen: the end of a log shows where a test stopped.
  constexpr size_t kLines = 12;
  std::vector<std::string_view> lines =
      absl::StrSplit(absl::StripSuffix(text, "\n"), '\n');
  if (lines.size() > kLines) lines.erase(lines.begin(), lines.end() - kLines);
  return absl::StrJoin(lines, "\n");
}

// One run of `check`.
class Batch {
 public:
  Batch(const XfstestsSuite &suite, std::span<const std::string> ids)
      : suite_(suite), ids_(ids) {}

  // Runs it, on the scratch file system that `new_scratch` makes. The results
  // that an earlier run left are taken away first.
  absl::Status Run(absl::FunctionRef<absl::Status()> new_scratch) {
    RETURN_IF_ERROR(DetachScratch(suite_));
    RETURN_IF_ERROR(new_scratch());
    for (const std::string &id : ids_) {
      for (std::string_view kind :
           {".notrun", ".out.bad", ".full", ".dmesg", ".mountfail"}) {
        RemoveAll(ResultPath(id, kind));
      }
    }
    std::vector<std::string> argv = suite_.check;
    argv.insert(argv.end(), ids_.begin(), ids_.end());
    // chosen: of a wrong output, more than the ten lines check shows itself.
    std::vector<std::pair<std::string, std::string>> environment = {
        {"DIFF_LENGTH", "40"}};
    auto print = [this](std::string_view piece) {
      absl::PrintF("%s", piece);
      static_cast<void>(std::fflush(stdout));
      if (suite_.ended) TellEnded(piece);
    };
    // The exit status says nothing that the results do not: it is 1 when a test
    // failed. A daemon that a mount left running holds the output open.
    ASSIGN_OR_RETURN(ProgramRun run,
                     RunProgram(argv.front(), argv, Capture::kOutput,
                                {.directory = suite_.directory,
                                 .environment = environment,
                                 .input = "",
                                 .on_output = print,
                                 .output_ends_with_child = true}));
    output_ = std::move(run.output);
    return absl::OkStatus();
  }

  // Adds the results to `results`, and returns the tests that have none.
  std::vector<std::string> Collect(std::vector<XfstestsResult> &results) const {
    std::vector<std::string_view> failed = Named(output_, "Failures:");
    std::vector<std::string_view> finished = Finished(output_);
    std::vector<std::string> missing;
    for (const std::string &id : ids_) {
      absl::StatusOr<std::string> why = Result(id, ".notrun");
      if (why.ok()) {
        results.push_back({.id = id,
                           .outcome = XfstestsOutcome::kNotRun,
                           .detail = XfstestsReason(*why)});
      } else if (absl::c_linear_search(failed, id)) {
        results.push_back({.id = id,
                           .outcome = XfstestsOutcome::kFail,
                           .detail = Evidence(id)});
      } else if (absl::c_linear_search(finished, id)) {
        results.push_back({.id = id, .outcome = XfstestsOutcome::kPass});
      } else {
        missing.push_back(id);
      }
    }
    return missing;
  }

  const std::string &Output() const { return output_; }

 private:
  // Tells suite_.ended of each test whose line ends in `piece`, the next of
  // check's output. The line of a test starts with its name.
  void TellEnded(std::string_view piece) {
    std::vector<std::string_view> ends = absl::StrSplit(piece, '\n');
    for (std::string_view end :
         absl::MakeConstSpan(ends).first(ends.size() - 1)) {
      absl::StrAppend(&line_, end);
      std::string_view name =
          std::string_view(line_).substr(0, line_.find(' '));
      if (absl::c_linear_search(ids_, name)) suite_.ended(name);
      line_.clear();
    }
    absl::StrAppend(&line_, ends.back());
  }

  std::string ResultPath(std::string_view id, std::string_view kind) const {
    return absl::StrCat(suite_.directory, "/results/", id, kind);
  }
  absl::StatusOr<std::string> Result(std::string_view id,
                                     std::string_view kind) const {
    return ReadFileToString(ResultPath(id, kind));
  }

  // What a failed test left, besides the wrong output that check has printed.
  std::string Evidence(std::string_view id) const {
    std::string evidence;
    for (std::string_view kind : {".mountfail", ".full", ".dmesg"}) {
      absl::StatusOr<std::string> text = Result(id, kind);
      if (!text.ok() || text->empty()) continue;
      absl::StrAppend(&evidence, id, kind, ":\n", Tail(*text), "\n");
    }
    return evidence;
  }

  const XfstestsSuite &suite_;
  std::span<const std::string> ids_;
  std::string output_;
  // What check has printed of the line it is at.
  std::string line_;
};

}  // namespace

std::string XfstestsLocalConfig(const XfstestsConfig &config) {
  std::pair<std::string_view, std::string_view> type =
      absl::StrSplit(config.type, absl::MaxSplits('.', 1));
  std::string text = absl::StrCat("export FSTYP=", type.first, "\n");
  if (!type.second.empty()) {
    absl::StrAppend(&text, "export FUSE_SUBTYP=.", type.second, "\n");
  }
  absl::StrAppend(&text, "export TEST_DEV=", config.test.source,
                  "\nexport TEST_DIR=", config.test.directory,
                  "\nexport SCRATCH_DEV=", config.scratch.source,
                  "\nexport SCRATCH_MNT=", config.scratch.directory, "\n");
  return text;
}

XfstestsSuite XfstestsInImage(const std::string &root,
                              const XfstestsConfig &config) {
  return {
      .directory = absl::StrCat(root, kSuite),
      // The guest's own chroot(8), then the image's programs.
      .check = {"/bin/chroot", root, "/usr/bin/env", "-C", std::string(kSuite),
                "PATH=/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin",
                "HOME=/root", "src/nsexec", "-i", "-z", "bash", "./check"},
      .scratch = absl::StrCat(root, config.scratch.directory)};
}

absl::StatusOr<std::vector<XfstestsResult>> RunXfstests(
    const XfstestsSuite &suite, std::span<const std::string> ids,
    absl::FunctionRef<absl::Status()> new_scratch) {
  if (suite.batch == 0) {
    return InvalidArgumentErrorBuilder() << "a batch of no tests";
  }
  std::vector<XfstestsResult> results;
  for (size_t begin = 0; begin < ids.size(); begin += suite.batch) {
    Batch batch(suite,
                ids.subspan(begin, std::min(suite.batch, ids.size() - begin)));
    RETURN_IF_ERROR(batch.Run(new_scratch));
    for (const std::string &id : batch.Collect(results)) {
      absl::PrintF("xfstests: %s had no result and runs again alone\n", id);
      Batch alone(suite, std::span(&id, 1));
      RETURN_IF_ERROR(alone.Run(new_scratch));
      if (!alone.Collect(results).empty()) {
        results.push_back(
            {.id = id,
             .outcome = XfstestsOutcome::kNoResult,
             .detail = absl::StrCat("check ended without a result:\n",
                                    Tail(alone.Output()))});
      }
    }
  }
  return results;
}

}  // namespace dcfs
